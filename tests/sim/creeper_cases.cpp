// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../../src/gameplay/boat.hpp"
#include "../../src/gameplay/mace.hpp"
#include <circuit/gameplay/damage.hpp>
#include "../../src/gameplay/creeper_hit.hpp"
#include "../../src/gameplay/zombie_combat.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/contracts/animal_health.hpp>
#include <circuit/contracts/creeper_event.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/living.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/runtime/strict.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <tuple>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
constexpr PlayerKey player{17, 20};
constexpr Vec3 feet{56.5, 64., 8.5};
constexpr auto level = DimensionId::overworld;
constexpr std::array games{"java-1.21.4", "java-1.21.8"};

struct Field {
    const VersionBundle& bundle;
    rt::EngineOptions options;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;

    explicit Field(std::string_view game) : bundle(**BundleRegistry::select_for_replay(game, portal_rules)) {
        WorldDump seed;
        seed.entity_namespace = circuit::entity::Uuid{161, 83};
        seed.next_entity_id = 1;
        open(seed);
        step({ticket(11, {3, 0}, 0), SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0},
              SetGameRule{"doMobLoot", 0}, SetGameRule{"mobGriefing", 0}, SetDifficulty{2}});
    }
    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 41, options, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, options, &state);
        require(strict->dump() == oracle->dump(), "same actors at restart");
    }
    WorldDump step(std::vector<CommandBody> input = {}) {
        const auto actions = admit(std::move(input));
        strict->advance(actions);
        oracle->advance(actions);
        auto state = strict->dump();
        const auto reference = oracle->dump();
        require(state == reference && digest(state) == digest(reference) && strict->trace() == oracle->trace() &&
                strict->events() == oracle->events() && strict->changes() == oracle->changes() &&
                strict->persistence() == oracle->persistence(), "same motion, combat, drops and column writes");
        return state;
    }
    // A command outside its contract is refused before the tick begins.
    bool refuses(CommandBody body) {
        const auto actions = admit({std::move(body)});
        for (auto* engine : {strict.get(), oracle.get()}) {
            const auto before = engine->dump();
            bool refused{};
            try { engine->advance(actions); } catch (const std::invalid_argument&) { refused = true; }
            if (!refused || engine->dump() != before) return false;
        }
        return true;
    }
    static Entity& add(WorldDump& state, Vec3 at = feet) {
        auto& e = state.level(level).entities.emplace_back(EntityKind::creeper);
        e.position = at;
        e.assign_spawn_id({state.next_entity_id++});
        e.uuid = {12, e.id.value};
        e.seeded = true;
        e.own_random = LevelRandom(773).state();
        auto& c = e.creeper();
        c.no_ai = c.no_gravity = c.persistent = true;
        return e;
    }
};

CIRCUIT_TEST("mob armor and damage-tag protection match the two releases for the same equipped hit") {
    using namespace circuit::gameplay::detail;
    for (const auto game : games) {
        const auto protocol = (*BundleRegistry::select_for_replay(game, portal_rules))->protocol;
        auto components = std::vector{std::byte{1}, std::byte{1}, std::byte{4}};
        if (protocol == 769) components.push_back(std::byte{1});
        const auto patch = ComponentPatch::make(protocol, {{10, components}}, {}, {});
        GameData data;
        data.damage_bypassing_armor = std::vector<std::string>{"minecraft:fall"};
        data.enchantments_of = [patch](const ComponentPatch& actual, bool stored) {
            std::vector<std::pair<std::uint32_t, std::int32_t>> values;
            if (!stored && actual == patch) values.emplace_back(1, 4);
            return values;
        };
        auto& rule = data.enchantment_effects[1];
        rule.slots = enchantments::slot_bit(equipment::Slot::head);
        enchantments::LevelValue value;
        value.kind = enchantments::LevelValue::Kind::linear;
        value.a = value.b = 1.f;
        rule.protection.push_back({{enchantments::ValueOperation::Kind::add, value, {}}, std::nullopt});
        // Recorded: four pieces with Blast Protection I leave 0.4 of the push
        // of a blast, four with IV nothing.
        enchantments::LevelValue steady;
        steady.kind = enchantments::LevelValue::Kind::linear;
        steady.a = steady.b = .15f;
        auto& footing = rule.attributes.emplace_back();
        footing.attribute = attributes::Attribute::explosion_knockback_resistance;
        footing.ids[static_cast<std::size_t>(equipment::Slot::head)] = "enchantment.blast_protection/head";
        footing.amount = steady;
        enchantments::DamageRequirement flame;
        flame.tags.push_back({{"minecraft:in_fire"}, true});
        rule.protection.push_back({{enchantments::ValueOperation::Kind::add, value, {}}, flame});
        for (auto kind : {EntityKind::skeleton, EntityKind::zombie, EntityKind::piglin}) {
            Entity actor{kind};
            actor.assign_spawn_id({1});
            actor.tick_count = 3;
            const ItemStack helmet{items::iron_helmet, 1, 0, patch};
            if (actor.undead_family()) {
                UndeadProfile gear;
                gear.equipment[5] = helmet;
                require(actor.undead().loadout.set(gear), "install the helmet");
            } else {
                actor.mob().health = 16.f;
                actor.mob().edit_equipped().profile.at(GearSlot::head) = helmet;
            }
            require(std::abs(blast_footing(&data, actor) - .6) < 1e-6 && !blast_footing(nullptr, actor),
                    "one piece with level IV takes 0.6 of the push");
            const auto check = [&](CreatureDefense defense, float expected) {
                auto copy = actor;
                const bool hit = copy.undead_family() ?
                    wound_zombie(copy, 8.f, true, false, false, false, defense) :
                    wound_hostile_mob(copy, 8.f, false, false, true, false, false, defense);
                const auto after = copy.undead_family() ? copy.undead().health : copy.mob().health;
                require(hit && std::abs(after - expected) < .00001f, "armor, then resistance, then protection");
                const auto& next = copy.undead_family() ? copy.undead().loadout.get().equipment[5] :
                                                         copy.mob().equipped().profile.at(GearSlot::head);
                require(next == helmet, "a mob's helmet takes no ordinary attack wear");
            };
            const bool pig = kind == EntityKind::piglin, skeleton = kind == EntityKind::skeleton;
            check(melee_defense(&data, actor), pig ? 9.38752f : skeleton ? 13.38752f : 13.49504f);
            using namespace circuit::contracts::animal_arrow_event;
            check(contact_defense(&data, actor, TraceKind::animal_environment_hurt, environment_flags(Environment::in_fire)),
                  pig ? 10.647039f : skeleton ? 14.647039f : 14.734079f);
            check(contact_defense(&data, actor, TraceKind::animal_fall_hurt, 0), pig ? 9.28f : 13.28f);
            data.damage_bypassing_enchantments = {"minecraft:player_attack"};
            check(melee_defense(&data, actor), pig ? 8.128f : skeleton ? 12.128f : 12.2560005f);
            data.damage_bypassing_enchantments.clear();
            rule.immunity.push_back(flame);
            require(contact_defense(&data, actor, TraceKind::animal_environment_hurt,
                                    environment_flags(Environment::in_fire)).immune &&
                    !melee_defense(&data, actor).immune, "immunity is source-specific");
            rule.immunity.clear();
        }
    }
}

CIRCUIT_TEST("the horseman damage window accepts only the excess and does not flash the victim") {
    using namespace circuit::gameplay::detail;
    for (const bool rider : {false, true}) {
        Entity actor{rider ? EntityKind::skeleton : EntityKind::skeleton_horse};
        const auto verify = [&](auto& state) {
            const auto damage = [&](float n) {
                return rider ? wound_zombie(actor, n, false, false) : wound_hostile_mob(actor, n, false);
            };
            state.spawn_guard = 50;
            const auto initial = state.health;
            require(damage(2.f) && !damage(2.f) && damage(3.f) &&
                    state.health == initial - 3.f && !state.hurt_time, "only the strongest hit counts");
            for (int n = 0; n < 49; ++n) state.age_wound();
            require(!damage(3.f) && !state.hurt_time, "the fiftieth turn is still protected");
            state.age_wound();
            require(damage(1.f) && state.hurt_time == 10 && state.health == initial - 4.f, "normal hits resume");
        };
        if (rider) verify(actor.skeleton());
        else verify(actor.mob());
    }
}

CIRCUIT_TEST("a cold skeleton horse returns as a linked pair in either entity order") {
    namespace boats = circuit::gameplay::detail::boats;
    for (const auto game : games) for (bool passenger_first : {false, true}) {
        Field f(game);
        const bool modern = f.bundle.protocol == 772;
        auto seed = f.step({place({56, 63, 8}, blocks::stone())});
        Field::add(seed);
        Field::add(seed);
        auto& actors = seed.level(level).entities;
        auto& horse = actors[passenger_first ? 1 : 0];
        auto& archer = actors[passenger_first ? 0 : 1];
        horse.set_kind(EntityKind::skeleton_horse);
        horse.on_ground = true;
        horse.mob().no_ai = horse.mob().persistent = true;
        auto& a = horse.mob().edit_equipped();
        a.jockey = archer.id;
        std::get<MountData>(a.profile.data).tame = true;
        archer.set_kind(EntityKind::skeleton);
        archer.position.y += .6187500357627869;
        archer.tick_count = 18;
        auto& s = archer.skeleton();
        s.no_ai = s.persistent = true;
        s.player_credit = 87;
        s.spawn_guard = 32;
        s.activity.last_hit = 2.f;
        require(archer.set_animal_attacker({player, 5, 5, 0, true, true, false, !modern}), "remember a live hit");
        require(boats::valid_links(seed), "linked before unload");
        f.open(seed);
        const auto hot = f.step();
        const auto& old = hot.overworld().entities.at(passenger_first ? 0 : 1);
        require(old.skeleton().spawn_guard == 31 && old.skeleton().activity.last_hit == 2.f,
                "hot continuation retains the damage threshold");
        f.open(seed);
        const auto cold = f.step({RemoveTicket{11}});
        f.open(cold);
        f.step({ticket(12, {3, 0}, 0)});
        const auto resumed = f.step();
        require(boats::valid_links(resumed), "mounted IDs remap in either order");
        // The rider is saved inside the horse and comes back after it.
        const auto& current = resumed.overworld().entities.at(1);
        require(current.uuid == archer.uuid && current.id != archer.id && !current.tick_count &&
                !current.skeleton().spawn_guard && !current.skeleton().activity.last_hit &&
                current.skeleton().player_credit == (modern ? 87 : 0) &&
                current.animal_attacker().player == modern, "only modern Anvil restores the player reference");
    }
}

CIRCUIT_TEST("skeleton traps produce four mounted archers once, keep seats across restart and detach on peaceful") {
    namespace boats = circuit::gameplay::detail::boats;
    for (const auto game : games) {
        Field f(game);
        const Vec3 at{51.5, 64., 8.5};
        auto seed = f.step({place({51, 63, 8}, blocks::stone()), place({61, 63, 8}, blocks::stone()),
                            PlayerPresence{player, {61.5, 64., 8.5}}, PlayerMode{player, 1}});
        auto& base = Field::add(seed, at);
        base.set_kind(EntityKind::skeleton_horse);
        base.mob().persistent = base.on_ground = true;
        std::get<MountData>(base.mob().edit_equipped().profile.data).trap = true;
        f.open(seed);
        auto ring = f.step();
        require(ring.overworld().entities.size() == 1, "the ten-block boundary is excluded");
        const Vec3 inside{57.5, 64., 8.5};
        ring = f.step({PlayerPresence{player, inside, true}});
        require(ring.overworld().entities.size() == 1, "observers cannot trigger a trap");
        ring = f.step({PlayerMode{player, 1}});
        require(boats::valid_links(ring), "every occupied carrier has one live rider at its seat");
        int bolts{}, archers{}, mounts{};
        for (const auto& e : ring.overworld().entities) {
            if (e.kind == EntityKind::lightning_bolt) {
                require(e.lightning().visual, "the trap flash cannot ignite the group");
                ++bolts;
            } else if (e.kind == EntityKind::skeleton_horse) {
                const auto& h = std::get<MountData>(e.mob().equipped().profile.data);
                require(!h.trap && h.tame && e.jockey().value, "the original and three new mounts are tame");
                ++mounts;
            } else if (e.kind == EntityKind::skeleton) {
                const auto& gear = e.skeleton().loadout.get().equipment;
                require(e.skeleton().persistent && gear[0].item == items::bow && gear[5].item == items::iron_helmet,
                        "mounted archers are persistent and equipped");
                ++archers;
            }
        }
        require(bolts == 1 && mounts == 4 && archers == 4, "one complete group with natural spawns disabled");
        const auto next = ring.next_entity_id;
        f.open(ring);
        const auto resumed = f.step();
        require(boats::valid_links(resumed) && resumed.next_entity_id == next, "no duplicate trap after restart");
        const auto calm = f.step({SetDifficulty{0}});
        require(boats::valid_links(calm), "despawn clears all vehicle links");
        for (const auto& e : calm.overworld().entities)
            require(e.kind != EntityKind::skeleton && !e.jockey().value, "no stale passenger after peaceful");
    }
}

CIRCUIT_TEST("a queued dried ghast update uses live hydration even with random ticks disabled") {
    Field f(games[1]);
    const auto block = [](int stage, bool wet) {
        return registry_block("dried_ghast", {{"facing", "west"}, {"hydration", std::to_string(stage)},
                                              {"waterlogged", wet ? "true" : "false"}});
    };
    const BlockPos wet{53,64,8}, dry{56,64,8}, hatch{59,64,8};
    std::vector<CommandBody> setup;
    for (auto at : {wet, dry, hatch}) {
        for (auto dir : all_directions) setup.push_back(place(at.relative(dir), blocks::stone()));
        setup.push_back(place(at, block(at == hatch ? 3 : 2, at != dry)));
    }
    auto seed = f.step(std::move(setup));
    auto& world = seed.level(level);
    const auto target = registry_tick_target(block(0, false));
    for (auto at : {wet, dry, hatch})
        world.ticks.push_back({TickList::block, {at, BlockType::other, seed.time + 1, 0, world.next_suborder++, target}});
    f.open(seed);
    const auto state = f.step();
    require(f.strict->block(level, wet) == block(3, true) && f.strict->block(level, dry) == block(1, false) &&
            f.strict->block(level, hatch) == blocks::water_source(), "one step, facing retained and water restored");
    require(state.overworld().entities.size() == 1, "one baby");
    const auto& e = state.overworld().entities.front();
    require(state.overworld().entities.size() == 1 && e.kind == EntityKind::happy_ghast &&
            e.mob().equipped().profile.age == -23999 && e.mob().health == 20.f &&
            std::get<HappyGhastData>(e.mob().equipped().profile.data).radius == 32,
            "one newborn participates in the same entity phase");
    const auto events = f.strict->events();
    require(std::ranges::count(events, TraceKind::ghast_hydration, &TraceRecord::kind) == 1 &&
            std::ranges::count(events, TraceKind::ghastling_spawn, &TraceRecord::kind) == 1 &&
            std::ranges::none_of(state.overworld().ticks, [&](const auto& t) {
                return t.list == TickList::block && t.tick.registry_target == target;
            }), "only wet changes sound, further changes require another random selection");
}

CIRCUIT_TEST("happy ghast cloud healing and age continue with AI disabled") {
    for (double y : {187.99, 188., 196., 196.01}) {
        Field f(games[1]);
        auto seed = f.step();
        auto& e = Field::add(seed, {feet.x, y, feet.z});
        e.set_kind(EntityKind::happy_ghast);
        e.mob().health = 17.f;
        e.mob().no_ai = true;
        e.tick_count = 19;
        e.mob().edit_equipped().profile.age = -1;
        f.open(seed);
        const auto state = f.step();
        const auto& current = state.overworld().entities.front();
        const auto& p = current.mob().equipped().profile;
        require(!p.age && !std::get<HappyGhastData>(p.data).radius &&
                current.mob().health == (y >= 188. && y <= 196. ? 18.f : 17.f),
                "cloud range is inclusive and must not initialize an AI home");
    }
}

CIRCUIT_TEST("strider warmth, buoyancy, water and solid lava landings follow distinct paths") {
    for (auto game : games) {
        Field f(game);
        for (int mode = 0; mode < 5; ++mode) {
            const bool fixed = mode == 2 || mode == 3;
            const auto base = f.strict->dump();
            auto seed = f.step({place({56, 63, 8}, mode == 4 ? circuit::gameplay::lava_source() : blocks::stone()),
                                place({56, 64, 8}, mode == 1 || mode == 2 ? circuit::gameplay::lava_source() :
                                       mode == 3 ? blocks::water_source() : blocks::air())});
            auto& e = Field::add(seed);
            e.set_kind(EntityKind::strider);
            e.mob().no_ai = fixed;
            e.mob().persistent = true;
            e.on_ground = false;
            if (mode == 4) e.position.y = 73.;
            f.open(seed);
            const auto world = f.step({SetDifficulty{0}});
            const auto& body = world.overworld().entities.front();
            require(body.kind == EntityKind::strider && body.mob().equipped().shivering == (mode == 0 || mode == 4),
                    "no artificial cold for NoAI or submerged bodies");
            if (mode == 1 || mode == 2)
                require(!body.on_ground && body.velocity.y == (fixed ? .05 : .01079999923706055) &&
                        body.mob().health == 20.f, "heat and first vertical impulse");
            if (mode == 3) {
                require(body.mob().health == 19.f, "NoAI still takes water damage");
                for (int i = 0; i < 9; ++i) f.step();
                require(f.strict->dump().overworld().entities.front().mob().health == 19.f, "water hurt window");
                require(f.step().overworld().entities.front().mob().health == 18.f, "next water exposure");
            }
            if (mode == 4) {
                for (int i = 1; i < 22; ++i) f.step();
                const auto after = f.strict->dump();
                const auto& rested = after.overworld().entities.front();
                require(rested.on_ground && rested.position.y == 63.5 && rested.mob().health == 14.f &&
                        !rested.mob().equipped().shivering, "exposed source catches the full landing");
            }
            f.open(base);
        }
    }
}

CIRCUIT_TEST("striders approach a nearby lava shore and breed on the release age boundary") {
    for (auto game : games) {
        Field f(game);
        std::vector<CommandBody> base;
        for (int x = 54; x <= 58; ++x) for (int z = 6; z <= 13; ++z)
            base.push_back(place({x, 63, z}, z < 11 ? blocks::stone() : circuit::gameplay::lava_source()));
        auto state = f.step(std::move(base));
        const auto initial = state;
        auto& e = Field::add(state);
        e.set_kind(EntityKind::strider);
        e.mob().persistent = true;
        e.on_ground = true;
        e.tick_count = 18;
        f.open(state);
        const auto first = f.step();
        const auto& walker = first.overworld().entities.front();
        const auto path = walker.ground_roam();
        require(path && path->goal == BlockPos{56, 64, 11} && walker.velocity.z > 0,
                "route ends directly above the exposed source");
        f.open(initial);
        auto family = initial;
        for (double dx : {0., 1.}) {
            auto& p = Field::add(family);
            p.set_kind(EntityKind::strider);
            p.mob().persistent = true;
            p.position.x += dx;
            p.mob().edit_equipped().profile.love = 600;
        }
        f.open(family);
        for (int tick = 0; tick < 57; ++tick) f.step();
        require(f.strict->dump().overworld().entities.size() == 2, "no early birth");
        const auto result = f.step();
        const auto& herd = result.overworld().entities;
        require(herd.size() == 3 && herd[2].mob().equipped().profile.age == -24000 &&
                herd[0].mob().equipped().profile.age == (f.bundle.protocol == 769 ? 5999 : 6000) &&
                herd[1].mob().equipped().profile.age == 5999, "birth and parent cooldowns");
    }
}

CIRCUIT_TEST("a lightning charge survives restart and extends the creeper blast with griefing off") {
    constexpr Vec3 strike{56.5, 64., 12.};
    constexpr BlockPos glass{57, 64, 12};
    for (auto game : games) {
        Field f(game);
        auto state = f.step({PlayerPresence{player, feet}, PlayerMode{player, 0}, SetGameRule{"doFireTick", 1},
                             place({56, 63, 8}, blocks::stone()), place({56, 63, 12}, blocks::obsidian()),
                             place(glass, blocks::glass())});
        auto& c = Field::add(state, strike).creeper();
        c.ignited = true;
        c.fuse = 2;
        c.explosion_radius = 1;
        f.open(state);
        const auto charged = f.step({SummonEntity{"minecraft:lightning_bolt", strike, {}}});
        require(charged.overworld().entities.front().creeper().powered &&
                charged.players.front().avatar->living.health == 20.f &&
                !f.strict->block(level, block_of(strike))->is_air(), "the bolt lights the ground and misses the player");
        const auto after = f.step();
        const auto events = f.strict->events();
        // At 3.5 blocks only the charged blast reaches the player, with impact 1/8.
        require(after.players.front().avatar->living.health == 17.03125f &&
                of_kind(events, TraceKind::player_blast).size() == 1 && f.strict->block(level, glass) == blocks::glass(),
                "the blast hurts and pushes the player while preserving glass");
        f.open(charged);
        require(f.step() == after && f.strict->events() == events, "the last fuse turn repeats after restart");
    }
}

CIRCUIT_TEST("an extinguished crossbow bolt hurts a creeper without setting it on fire") {
    for (auto game : games) for (bool burning : {false, true}) {
        Field field(game);
        auto state = field.step();
        Field::add(state);
        auto& bolt = Field::add(state, {feet.x - 1.5, feet.y + .5, feet.z});
        bolt.set_kind(EntityKind::arrow);
        bolt.velocity = {2., 0., 0.};
        auto& shot = bolt.arrow().shot.emplace();
        shot.set_mob_owner({20, 31});
        shot.weapon = {items::crossbow, 1};
        shot.pickup_disabled = shot.has_origin = true;
        bolt.arrow().fire = burning ? 80 : field.bundle.protocol == 769 ? -1 : 0;
        field.open(state);
        const auto after = field.step();
        const auto& actors = after.overworld().entities;
        require(actors.size() == 1 && actors.front().creeper().health == 16.f, "the bolt hit");
        require(actors.front().creeper().activity.arrow_fire == (burning ? 100 : 0), "only a burning bolt ignites");
        field.open(after);
    }
}

CIRCUIT_TEST("creeper countdown survives hot recovery and starts over only on a true unload") {
    for (auto game : games) {
        Field field(game);
        auto initial = field.step();
        auto& subject = Field::add(initial);
        auto& c = subject.creeper();
        c.powered = c.ignited = c.silent = true;
        c.fuse = 240;
        c.swell = 238;
        c.explosion_radius = 1;
        field.open(initial);
        const auto hot = field.step();
        require(hot.overworld().entities.at(0).creeper().swell == 239, "one remaining turn");
        const auto done = field.step();
        const auto events = field.strict->events();
        const auto blast = std::ranges::find(events, TraceKind::creeper_blast_source, &TraceRecord::kind);
        require(done.overworld().entities.empty() && blast != events.end() && events.end() - blast >= 3 &&
                creeper_event::blast(*blast) && blast->a == subject.id.value && blast->b == 2 && !blast->c &&
                blast[1].kind == TraceKind::explosion && blast[2].kind == TraceKind::entity_removed,
                "charged explosion precedes removal without item drops");
        field.open(hot);
        require(field.step() == done && field.strict->events() == events, "exact hot continuation");
        field.open(hot);
        const auto cold = field.step({RemoveTicket{11}});
        require(cold.overworld().entities.at(0).creeper().swell == 239, "waiting for the next load");
        field.open(cold);
        const auto pending = field.step({ticket(12, {3, 0}, 0)});
        require(pending.overworld().entities.at(0).creeper().swell == 239, "ticket has not activated");
        const auto resumed = field.step();
        const auto& next = resumed.overworld().entities.at(0);
        require(next.uuid == subject.uuid && next.id != subject.id && next.creeper().ignited &&
                next.creeper().powered && !next.creeper().swell && next.creeper().fuse == 240,
                "recreated running identity, unchanged configured fuse");
        require(next.tick_count == 0 && of_kind(field.strict->events(), TraceKind::creeper_fuse).empty(),
                "returning an entity does not advance its clock");
        field.open(resumed);
        const auto first = field.step();
        const auto& running = first.overworld().entities.at(0);
        require(running.tick_count == 1 && running.creeper().swell == 1 && running.id == next.id,
                "the next active turn starts a new countdown");
        const auto start = of_kind(field.strict->events(), TraceKind::creeper_fuse);
        require(start.size() == 1 && creeper_event::action(start[0]) == creeper_event::Action::start &&
                !start[0].b, "silent start with a real timer");
    }
}

CIRCUIT_TEST("creeper attack credit counts active turns and changes only on a real column return") {
    for (auto game : games) {
        Field field(game);
        const bool modern = field.bundle.protocol == 772;
        auto initial = field.step();
        auto& victim = Field::add(initial);
        victim.tick_count = 18;
        victim.creeper().player_credit = 87;
        if (modern)
            require(victim.set_animal_attacker({player, 5, 5, 0, true, true, false}), "hurt at turn five");
        field.open(initial);
        const auto hot = field.step();
        const auto& stayed = hot.overworld().entities.front();
        require(stayed.tick_count == 19 && stayed.creeper().player_credit == 86 &&
                stayed.animal_attacker() == victim.animal_attacker(), "a hot checkpoint cannot rebase the two clocks");

        field.open(initial);
        const auto left = field.step({RemoveTicket{11}});
        field.open(left);
        field.step({ticket(12, {3, 0}, 0)});
        const auto resumed = field.step();
        const auto& actor = resumed.overworld().entities.front();
        require(actor.uuid == victim.uuid && actor.id != victim.id && !actor.tick_count &&
                actor.creeper().player_credit == (modern ? 87 : 0), "release-specific credit after a true reload");
        const auto received = actor.animal_attacker();
        if (!modern) {
            require(!received.present(), "no player reference in 769");
            continue;
        }
        require(received.player_stamp == -13 && received.mob_stamp == 13 && received.player && received.mob &&
                received.owner == player && received.elapsed(0) == -13, "saved age becomes a new mob timestamp");
        field.open(resumed);
        for (int n = 1; n <= 114; ++n) {
            if (n == 87 || n == 113) {
                const auto saved = field.strict->dump();
                field.open(saved);
            }
            const auto current = field.step();
            const auto& ticked = current.overworld().entities.front();
            const auto source = ticked.animal_attacker();
            require(source.player == (n <= 87) && source.mob == (n <= 113) &&
                    ticked.creeper().player_credit == std::max(0, 87 - n) &&
                    source.elapsed(ticked.tick_count) == (n <= 113 ? n - 13 : 0),
                    "retain a zero-memory player and an elapsed-100 attacker until their next turn");
        }
    }
}

CIRCUIT_TEST("creeper death awards experience only for a remaining player credit in each release") {
    for (auto game : games) {
        for (bool reload : {false, true}) {
            Field field(game);
            auto initial = field.step({SetGameRule{"doMobLoot", 1}});
            auto& victim = Field::add(initial);
            victim.creeper().health = 1;
            victim.tick_count = 18;
            victim.creeper().player_credit = 87;
            if (field.bundle.protocol == 772)
                require(victim.set_animal_attacker({player, 5, 5, 0, true, true, false}), "last hit retained");
            const auto uuid = victim.uuid;
            auto& bomb = Field::add(initial, {feet.x + 1, feet.y, feet.z});
            bomb.creeper().ignited = true;
            bomb.creeper().fuse = 1;
            field.open(initial);
            if (reload) {
                const auto left = field.step({RemoveTicket{11}});
                field.open(left);
                field.step({ticket(12, {3, 0}, 0)});
                field.step();
            }
            const auto state = field.step();
            int experience = 0;
            bool dead = false;
            for (const auto& e : state.overworld().entities) {
                if (e.uuid == uuid) dead = !e.creeper().health;
                if (e.kind == EntityKind::experience_orb) experience += e.orb().experience * e.orb().orbs;
            }
            require(dead && experience == (reload && field.bundle.protocol == 769 ? 0 : 5),
                    "an environmental kill before expiry uses the persisted player credit");
        }
    }
}

Entity& place_cloud(WorldDump& state, std::vector<effects::Effect> list, std::uint16_t age = 9) {
    auto& cloud = Field::add(state);
    cloud.set_kind(EntityKind::area_effect_cloud);
    cloud.tick_count = cloud.area_cloud().age = age;
    cloud.area_cloud().effects = std::move(list);
    return cloud;
}

CIRCUIT_TEST("creeper cloud spawns between explosion and removal and starts shrinking on turn ten") {
    for (auto game : games) {
        Field field(game);
        auto initial = field.step();
        auto& source = Field::add(initial);
        source.creeper().fuse = 2;
        source.creeper().explosion_radius = 0;
        source.creeper().ignited = true;
        require(source.set_splash_effects({{0, {{1, 608}, {0, 900}}}, {18, {{0, 403}}}}), "effect layers");
        field.open(initial);
        field.step();
        auto state = field.step();
        const auto log = field.strict->events();
        const auto blast = std::ranges::find(log, TraceKind::explosion, &TraceRecord::kind);
        const auto spawn = std::ranges::find(log, TraceKind::entity_spawned, &TraceRecord::kind);
        const auto old = std::ranges::find(log, TraceKind::entity_removed, &TraceRecord::kind);
        require(blast < spawn && spawn < old && old != log.end() && old->a == source.id.value,
                "clients can pair the new cloud with the retiring creeper");
        const auto& emitted = state.overworld().entities.front();
        require(emitted.kind == EntityKind::area_effect_cloud && emitted.id.value == spawn->a &&
                emitted.position == feet && emitted.uuid != source.uuid && !emitted.area_cloud().waiting() &&
                emitted.area_cloud().age == 0 && emitted.area_cloud().effects ==
                    std::vector<effects::Effect>{{0, {{1, 607}}}, {18, {{0, 402}}}},
                "only the visible levels at the start of the detonation turn are copied");
        float radius = 2.5f;
        for (int age = 1; age <= 249; ++age) {
            if (age == 10 || age == 124 || age == 249) field.open(state);
            state = field.step();
            if (age == 249) {
                require(state.overworld().entities.empty() &&
                        of_kind(field.strict->events(), TraceKind::entity_removed).size() == 1,
                        "an untouched cloud expires before its nominal duration");
                continue;
            }
            if (age >= 10) radius += -.008333334f;
            const auto& cloud = state.overworld().entities.at(0).area_cloud();
            require(cloud.age == age && cloud.waiting() == (age < 10) && cloud.radius == radius && cloud.valid(),
                    "one float subtraction per active tick");
        }
        require(radius == .5083282f, "last radius on both releases");
    }
}

CIRCUIT_TEST("creeper cloud uses the advancing radius and a strict vertical overlap") {
    for (auto game : games) {
        for (const auto& [dx, dy, hit] : std::array<std::tuple<double, double, bool>, 5>{{
                 {2.49166, 0., true}, {2.49167, 0., false}, {2.49, .499999, true},
                 {2.40, .5, false}, {.5, -1.75, false}}}) {
            Field field(game);
            auto initial = field.step();
            Field::add(initial, {feet.x + dx, feet.y + dy, feet.z});
            place_cloud(initial, {{0, {{1, 607}}}});
            field.open(initial);
            const auto after = field.step();
            const auto& bodies = after.overworld().entities;
            require(!bodies[0].animal_effects().empty() == hit &&
                    bodies[1].area_cloud().victims.size() == (hit ? 1U : 0U), "cylindrical boundary");
        }
        Field field(game);
        auto initial = field.step();
        for (int i = 0; i < 7; ++i) Field::add(initial, {feet.x + .05 * i, feet.y, feet.z});
        place_cloud(initial, {{0, {{0, 3}}}, {1, {{0, -1}}}});
        field.open(initial);
        const auto state = field.step();
        const auto& bodies = state.overworld().entities;
        require(bodies.size() == 7, "the fourth contact exhausted the cloud");
        for (std::size_t i = 0; i < bodies.size(); ++i) {
            const auto& list = bodies[i].animal_effects();
            const auto amount = field.bundle.protocol == 772 ? 1 : 3;
            require(i < 4 ? list.size() == 2 && list[0].levels.front().duration == amount &&
                            list[1].levels.front().duration == effects::infinite : list.empty(),
                    "re-evaluate each later target and retain a one-tick minimum");
        }
    }
}

CIRCUIT_TEST("creeper cloud retains reapplication across a checkpoint but not a real unload") {
    for (auto game : games) {
        Field field(game);
        auto initial = field.step();
        Field::add(initial, {feet.x + .25, feet.y, feet.z});
        place_cloud(initial, {{0, {{1, 607}}}, {18, {{0, 402}}}});
        field.open(initial);
        const auto first = field.step();
        const auto updated = of_kind(field.strict->events(), TraceKind::animal_cloud_effect);
        const auto speed = field.bundle.protocol == 772 ? 151 : 607;
        const auto poison = field.bundle.protocol == 772 ? 100 : 402;
        const auto& list = first.overworld().entities.front().animal_effects();
        require(updated.size() == 2 && updated[0].b == 1 && updated[0].key.root == 2 &&
                list[0].levels[0].duration == speed && list[1].levels[0].duration == poison &&
                first.overworld().entities.back().area_cloud().victims.front().until == 30,
                "the target already ran and retains the full applied dose");
        field.step();
        field.step();
        const auto saved = field.step();
        const auto& original = saved.overworld().entities.back();
        require(original.area_cloud().age == 13 && original.area_cloud().radius == 1.9666666f,
                "observed state on the last loaded turn");
        field.open(saved);
        for (int i = 14; i <= 30; ++i) {
            const auto next = field.step();
            const auto time = next.overworld().entities.front().animal_effects().front().levels.front().duration;
            require(time == (i == 30 ? speed : speed - (i - 10)), "only repeat on the twentieth tick");
        }
        field.open(saved);
        const auto cold = field.step({RemoveTicket{11}});
        field.open(cold);
        field.step({ticket(12, {3, 0}, 0)});
        const auto resumed = field.step();
        const auto& returned = resumed.overworld().entities.back();
        require(returned.uuid == original.uuid && returned.id != original.id &&
                returned.area_cloud().age == 13 && returned.area_cloud().radius == 1.9666666f &&
                returned.area_cloud().victims.empty(), "real unload drops only the contact list");
        field.step();
        const auto repeated = field.step();
        require(repeated.overworld().entities.back().area_cloud().radius == 1.4499999f &&
                repeated.overworld().entities.front().animal_effects().front().levels.front().duration == speed,
                "first application on the saved age cadence, independent of the new actor clock");
    }
}

CIRCUIT_TEST("creeper cloud differentiates an immune target from a retained stronger effect") {
    for (auto game : games) {
        for (const auto kind : {EntityKind::zombie, EntityKind::drowned, EntityKind::skeleton,
                                EntityKind::stray, EntityKind::bogged, EntityKind::zombified_piglin}) {
            Field field(game);
            auto initial = field.step({SetDayTime{18000}});
            auto& actor = Field::add(initial, {feet.x, feet.y, feet.z + 1});
            actor.set_kind(kind);
            actor.undead().no_ai = actor.undead().no_gravity = actor.undead().persistent = true;
            require(actor.set_splash_effects({{0, {{2, 1000}}}}), "stronger, longer effect on the target");
            place_cloud(initial, {{9, {{0, 600}}}, {18, {{0, 600}}}});
            field.open(initial);
            const auto immune = field.step();
            const auto& untouched = immune.overworld().entities.back().area_cloud();
            require(untouched.victims.empty() && untouched.radius == 2.4916666f &&
                    immune.overworld().entities.front().animal_effects().size() == 1 &&
                    of_kind(field.strict->events(), TraceKind::animal_cloud_effect).empty(),
                    "regeneration and poison cannot consume a dose on an undead creature");
            initial.level(level).entities.back().area_cloud().effects = {{0, {{1, 601}}}};
            field.open(initial);
            const auto stronger = field.step();
            const auto& current = stronger.overworld().entities.front().animal_effects();
            const auto& cloud = stronger.overworld().entities.back().area_cloud();
            require(cloud.victims.size() == 1 && cloud.radius == 1.9916666f &&
                    current.size() == 1 && current.front().levels.size() == 1 &&
                    current.front().levels.front().duration == 999 &&
                    of_kind(field.strict->events(), TraceKind::animal_cloud_effect).empty(),
                    "a weaker but compatible effect consumes one dose without displacing the active one");
            initial.level(level).entities.back().area_cloud().effects = {{19, {{0, 605}}}};
            field.open(initial);
            const auto applied = field.step();
            const auto& received = applied.overworld().entities.front().animal_effects();
            require(received.size() == 2 && received.back().id == 19 &&
                    received.back().levels[0].duration == (field.bundle.protocol == 772 ? 151 : 605) &&
                    of_kind(field.strict->events(), TraceKind::animal_cloud_effect).size() == 1,
                    "a newly visible effect keeps its own clock");
            field.open(applied);
            const auto again = field.step();
            require(again.overworld().entities.front().animal_effects().back().levels[0].duration ==
                    received.back().levels[0].duration - 1, "continue both layers on a restored actor");
        }
    }
}

CIRCUIT_TEST("creeper cloud instant effects invert on undead and preserve indirect magic attribution") {
    for (auto game : games) {
        for (auto kind : {EntityKind::creeper, EntityKind::zombie, EntityKind::skeleton}) {
            for (int amplifier : {-1, 0, 4}) {
                Field field(game);
                auto initial = field.step({SetDayTime{18000}});
                auto& actor = Field::add(initial, {feet.x + .6, feet.y, feet.z});
                const bool undead = kind != EntityKind::creeper;
                if (undead) {
                    actor.set_kind(kind);
                    actor.undead().no_ai = actor.undead().no_gravity = actor.undead().persistent = true;
                    actor.undead().health = 4;
                } else actor.creeper().health = 4;
                if (amplifier >= 0) require(actor.set_splash_effects({{10, {{amplifier, 80}}}}), "resistance");
                const auto harm = static_cast<std::uint8_t>(undead ? 5 : 6);
                const auto heal = static_cast<std::uint8_t>(undead ? 6 : 5);
                const auto source = place_cloud(initial, {{harm, {{0, 240}}}}).id;
                field.open(initial);
                const auto damaged = field.step();
                const auto& body = damaged.overworld().entities.front();
                const auto life = undead ? body.undead().health : body.creeper().health;
                const auto events = field.strict->events();
                const auto direct = std::ranges::find(events, TraceKind::player_splash_source, &TraceRecord::kind);
                const auto expected = amplifier < 0 ? 1.f : amplifier == 0 ? 1.6f : 4.f;
                require(std::abs(life - expected) < 1e-5f && direct != events.end() && events.end() - direct >= 2 &&
                        direct->a == 0 && direct->b == 0 && direct->c == source.value &&
                        direct[1].kind == TraceKind::animal_splash_hurt && direct[1].a == body.id.value,
                        "half-strength indirect damage has a direct cloud and no thrower");
                initial.level(level).entities.back().area_cloud().effects = {{heal, {{0, 240}}}};
                field.open(initial);
                const auto healed = field.step();
                const auto& restored = healed.overworld().entities.front();
                require((undead ? restored.undead().health : restored.creeper().health) == 6.f &&
                        of_kind(field.strict->events(), TraceKind::player_splash_source).empty(),
                        "two health points regardless of Resistance");
            }
        }
    }
}

CIRCUIT_TEST("End crystal placement checks the first cell and both cells of the exclusion box") {
    for (auto game : games) for (const auto creative : {false, true}) {
        Field field(game);
        constexpr BlockPos base{56, 63, 10}, lower{56, 64, 10}, upper{56, 65, 10};
        const PlayerUse use{.player = player, .slot = 36, .pos = base, .face = Direction::up,
                            .survival = !creative, .reach = 3, .free = 3};
        const auto failed = field.step({PlayerPresence{player, feet}, PlayerMode{player, static_cast<std::uint8_t>(creative)},
            SetPlayerSlot{player, 36, {items::end_crystal, 2}}, place(base, blocks::stone()), use,
            place(base, blocks::obsidian()), place(lower, blocks::stone()), use});
        require(failed.overworld().entities.empty() && failed.players.front().slots[36].count == 2,
                "a wrong pedestal or a blocked first cell leaves the stack alone");
        const auto ready = field.step({place(lower, blocks::air()), place(upper, blocks::stone()), use, use});
        require(ready.overworld().entities.size() == 1 &&
                ready.players.front().slots[36].count == (creative ? 2 : 1), "one accepted use despite a low ceiling");
        const auto& gem = ready.overworld().entities.front();
        require(gem.kind == EntityKind::end_crystal && !gem.crystal().bottom && !gem.crystal().beam &&
                gem.position == Vec3{56.5, 64., 10.5}, "placed crystals have no pedestal or beam");
        field.open(ready);
        const auto same = field.step({use});
        require(same.overworld().entities.size() == 1 && same.overworld().entities.front().id == gem.id &&
                same.players.front().slots[36] == ready.players.front().slots[36], "an overlapping entity survives reload");
    }
}

CIRCUIT_TEST("End crystals retire before their single explosion and only a creative strike defeats Invulnerable") {
    for (auto game : games) {
        Field field(game);
        SummonEntity first{"minecraft:end_crystal", {56.5, 64., 10.5}, {}};
        auto& flags = first.crystal.emplace();
        flags.invulnerable = true;
        flags.beam = BlockPos{-3, 7, 1};
        SummonEntity next{"minecraft:end_crystal", {59.5, 64., 10.5}, {}};
        next.crystal.emplace();
        const auto ready = field.step({PlayerPresence{player, feet}, PlayerMode{player, 0}, first, next});
        require(ready.overworld().entities.size() == 2, "two summoned crystals");
        const auto& original = ready.overworld().entities.front();
        require(original.crystal().bottom && original.crystal().beam == flags.beam, "summon fields");
        const auto hit = PlayerAttackAnimal{player, original.id, 30};
        const auto blocked = field.step({hit});
        require(blocked.overworld().entities.size() == 2 &&
                of_kind(field.strict->events(), TraceKind::explosion).empty(), "an ordinary strike cannot detonate it");
        field.open(blocked);
        const auto after = field.step({PlayerMode{player, 1}, hit});
        const auto& events = field.strict->events();
        const auto trigger = std::ranges::find(events, TraceKind::crystal_detonation, &TraceRecord::kind);
        const auto blast = std::ranges::find(events, TraceKind::explosion, &TraceRecord::kind);
        require(trigger < blast && blast != events.end() && trigger->a == original.id.value &&
                trigger[1].kind == TraceKind::entity_removed && trigger[1].a == original.id.value &&
                blast[-1].kind == TraceKind::crystal_blast_source &&
                blast[-1].a == original.id.value && blast[-1].b == player.hi && blast[-1].c == player.lo,
                "the vanished crystal is still the direct source of the explosion");
        require(of_kind(events, TraceKind::explosion).size() == 1 && after.overworld().entities.empty() &&
                after.players.front().avatar->living.health == 20, "one blast destroys nearby crystals without recursion");
    }
}
CIRCUIT_TEST("creeper cloud doses both playing modes but skips a spectator") {
    for (auto game : games) for (const auto mode : {0, 1, 3}) {
        Field field(game);
        auto initial = field.step({PlayerPresence{player, feet}, PlayerMode{player, static_cast<std::uint8_t>(mode)},
                                   place({56, 63, 8}, blocks::stone())});
        auto& cloud = place_cloud(initial, {{0, {{1, 607}}}, {6, {{0, 240}}}});
        cloud.position.z += 1;
        field.open(initial);
        const auto state = field.step();
        const auto& life = state.players.front().avatar->living;
        const auto& current = state.overworld().entities.front().area_cloud();
        const auto effects = of_kind(field.strict->events(), TraceKind::player_cloud_effect);
        const auto sources = of_kind(field.strict->events(), TraceKind::player_splash_source);
        require(life.health == (mode == 0 ? 17.f : 20.f) && sources.size() == (mode == 0 ? 1U : 0U) &&
                current.victims.size() == (mode == 3 ? 0U : 1U) && effects.size() == (mode == 3 ? 0U : 1U),
                "spectators consume no dose and creative players still receive a visible effect");
        if (mode != 3)
            require(effects.front().key.root == cloud.id.value && effects.front().a == player.hi &&
                    effects.front().b == player.lo && effects.front().pos == block_of(cloud.position),
                    "the source and player key survive a shared effect delivery");
    }
}

CIRCUIT_TEST("creeper ignition respects a broken tool and rejects stale hands") {
    for (auto game : games) {
        Field field(game);
        auto initial = field.step({PlayerPresence{player, feet}, PlayerMode{player, 0},
                                   SetPlayerSlot{player, 45, {items::flint_and_steel, 1, 63}}});
        const auto id = Field::add(initial, {56.5, 64., 10.5}).id;
        field.open(initial);
        auto state = field.step({SetPlayerSlot{player, 45, {items::stick, 1}}, PlayerIgniteCreeper{player, id, 1}});
        require(!state.overworld().entities.at(0).creeper().ignited &&
                of_kind(field.strict->events(), TraceKind::creeper_igniter).empty(), "empty action on a stale hand");
        field.open(initial);
        state = field.step({PlayerIgniteCreeper{player, id, 1}});
        const auto log = field.strict->events();
        const auto user = std::ranges::find(log, TraceKind::creeper_igniter, &TraceRecord::kind);
        require(user != log.end() && log.end() - user >= 2 && creeper_event::ignition(*user, user[1]) &&
                (user[1].b & creeper_event::broken) && (user[1].b & creeper_event::offhand) &&
                field.strict->player(player)->slots[45].empty() && state.overworld().entities.at(0).creeper().swell == 1,
                "last use of the offhand tool");
        const auto repeat = field.step({SetPlayerSlot{player, 36, {items::fire_charge, 2}},
                                        PlayerIgniteCreeper{player, id, 0}});
        require(field.strict->player(player)->slots[36].count == 1 &&
                repeat.overworld().entities.at(0).creeper().swell == 2 &&
                of_kind(field.strict->events(), TraceKind::creeper_fuse).size() == 1,
                "one charge but no second priming sound");
    }
}

CIRCUIT_TEST("creeper landing counts the current release's final step and reserves five further turns") {
    for (auto game : games) {
        Field field(game);
        auto initial = field.step({place({56, 63, 8}, blocks::stone())});
        for (int start : {0, 1, 4, 12, 18}) {
            auto state = initial;
            auto& e = Field::add(state, {56.5, 66., 8.5});
            auto& c = e.creeper();
            c.no_ai = c.no_gravity = false;
            c.ignited = true;
            c.explosion_radius = 0;
            e.velocity.y = -3;
            e.fall_distance = start;
            field.open(state);
            const auto landed = field.step();
            const auto& body = landed.overworld().entities.at(0);
            const int height = start + (field.bundle.protocol == 772 ? 2 : 0);
            require(body.on_ground && body.position == feet && body.creeper().swell == std::min(25, 1 + height * 3 / 2) &&
                    body.creeper().health == 20 - std::max(0, height - 3), "health and countdown share fall distance");
        }
    }
}

CIRCUIT_TEST("gliding lowers the target of a creeper blast and clears an overhead cloud and wind charge") {
    for (auto game : games) {
        Field f(game);
        auto start = f.step({PlayerPresence{player, feet}, PlayerMode{player, 0}, SetPlayerSlot{player, 6, {items::elytra, 1}}});
        auto& avatar = *start.players.front().avatar;
        avatar.on_ground = false;
        avatar.clear_motion();
        f.open(start);
        auto flying = f.step({PlayerGlide{player}});
        require(flying.players.front().avatar->glide.has_value(), "in flight before the blast");
        place_cloud(flying, {{0, {{0, 400}}}}).position.y += 1.;
        auto& shot = Field::add(flying, {54.5, 65.4, 8.5});
        shot.set_kind(EntityKind::wind_charge);
        shot.velocity.x = 2.2;
        auto& c = Field::add(flying, {56.5, 64., 10.}).creeper();
        c.ignited = true;
        c.fuse = c.explosion_radius = 1;
        f.open(flying);
        const auto after = f.step();
        const auto& bodies = after.overworld().entities;
        // The creeper itself stands in the cloud; the player lies below it.
        const auto& victims = bodies.front().area_cloud().victims;
        require(std::ranges::none_of(victims, [](const auto& v) { return v.player; }) &&
                std::ranges::count(bodies, EntityKind::wind_charge, &Entity::kind) == 1, "both clear the low body");
        const auto log = f.strict->events();
        const auto push = std::ranges::find(log, TraceKind::player_blast, &TraceRecord::kind);
        require(push != log.end() && log.end() - push >= 2 && push[1].kind == TraceKind::player_impulse &&
                bits_double(push[1].c) < 0. &&
                std::abs(bits_double(push[1].b) / -bits_double(push[1].c) - .4f / 1.5) < 1.e-10,
                "the radial push points at the gliding player's eyes");
    }
}

CIRCUIT_TEST("creeper blast scales raw damage before armor and preserves shield and radius boundary impulses") {
    for (auto game : games) {
        Field field(game);
        const auto start = field.step({PlayerPresence{player, feet}, PlayerMode{player, 0},
                                       SetPlayerSlot{player, 45, {items::shield, 1}}, place({56, 63, 8}, blocks::stone())});
        for (const bool guard : {false, true}) {
            auto state = start;
            auto& c = Field::add(state, {56.5, 64., 10.5}).creeper();
            c.ignited = c.powered = true;
            c.fuse = c.explosion_radius = 1;
            field.open(state);
            std::vector<CommandBody> actions{PlayerMove{player, feet, 0, 0, true}};
            if (guard) actions.emplace_back(PlayerShield{player, 45});
            field.step(std::move(actions));
            const auto log = field.strict->events();
            const auto src = std::ranges::find(log, TraceKind::creeper_blast_source, &TraceRecord::kind);
            require(src != log.end() && log.end() - src >= 7 &&
                    src[1].kind == TraceKind::player_hurt && bool(src[1].c & hurt_event::blocked) == guard &&
                    (src[1].c & hurt_event::impulse) && src[2].kind == TraceKind::player_impulse &&
                    src[3].kind == TraceKind::creeper_blast_source && src[4].kind == TraceKind::explosion &&
                    src[5].kind == TraceKind::player_blast && src[6].kind == TraceKind::player_impulse,
                    "adjacent hurt velocity followed by raw blast impulse");
            const auto player_state = field.strict->player(player);
            require(player_state->avatar->living.health == (guard ? 20.f : 8.5f) &&
                    std::abs(bits_double(src[6].b) - .31471087134407905) < 1e-12 &&
                    std::abs(bits_double(src[6].c) + .3885319387873416) < 1e-12,
                    "shield suppresses damage while retaining the radial impulse");
            require(static_cast<int>(8000 * bits_double(src[2].b)) == (guard ? 4976 : 1225) &&
                    static_cast<int>(8000 * bits_double(src[2].c)) == (guard ? 486 : -1697),
                    "grounded motion after guard or direct hit");
        }
        for (double offset : {2., 2.000001}) {
            auto state = start;
            auto& c = Field::add(state, {feet.x, feet.y, feet.z + offset}).creeper();
            c.fuse = c.explosion_radius = 1;
            c.ignited = true;
            field.open(state);
            field.step();
            const auto pushes = of_kind(field.strict->events(), TraceKind::player_blast);
            require(field.strict->player(player)->avatar->living.health == (offset == 2. ? 19.f : 20.f) &&
                    pushes.size() == (offset == 2. ? 1u : 0u), "one point on the boundary, none beyond");
        }
    }
}

Entity& ground_actor(WorldDump& state, EntityKind kind, Vec3 position = feet) {
    auto& e = state.level(level).entities.emplace_back(kind);
    e.position = position;
    e.assign_spawn_id({state.next_entity_id++});
    e.uuid = {21, e.id.value};
    e.seeded = true;
    e.own_random = LevelRandom(4411).state();
    e.mob().persistent = true;
    e.mob().no_gravity = true;
    return e;
}

CIRCUIT_TEST("lightning and creeper clouds reach the top of a tall creature below them") {
    for (auto game : games) for (bool overlap : {false, true}) {
        Field f(game);
        auto state = f.step({SetGameRule{"doFireTick", 0}});
        // Both volumes start at 64. The golem's feet stay in cell 61.
        auto& golem = ground_actor(state, EntityKind::iron_golem, {feet.x, overlap ? 61.5 : 61.2, feet.z});
        golem.mob().no_ai = true;
        place_cloud(state, {{0, {{0, 400}}}});
        f.open(state);
        const auto after = f.step({SummonEntity{"minecraft:lightning_bolt", {feet.x, 67., feet.z}, {}}});
        const auto& body = after.overworld().entities.front();
        require(body.mob().health == (overlap ? 95.f : 100.f), "only an overlapping head takes the strike");
        require(!body.animal_effects().empty() == overlap, "only an overlapping head takes the dose");
    }
}

CIRCUIT_TEST("an End crystal cannot be placed inside a slime centered beyond the pedestal search") {
    constexpr BlockPos base{56, 63, 10};
    const PlayerUse use{.player = player, .slot = 36, .pos = base, .face = Direction::up,
                        .survival = true, .reach = 3, .free = 3};
    for (auto game : games) for (bool overlap : {false, true}) {
        Field f(game);
        auto state = f.step({PlayerPresence{player, {54.5, 64., 10.5}}, PlayerMode{player, 0},
                             SetPlayerSlot{player, 36, {items::end_crystal, 1}}, place(base, blocks::obsidian())});
        auto& slime = ground_actor(state, EntityKind::slime, {overlap ? 61.5 : 62.5, 64., 10.5});
        slime.mob().slime.size = 20;
        slime.mob().no_ai = true;
        f.open(state);
        const auto after = f.step({use});
        require(std::ranges::count(after.overworld().entities, EntityKind::end_crystal, &Entity::kind) ==
                    (overlap ? 0 : 1) && after.players.front().slots[36].empty() == !overlap,
                "an obstructed placement leaves the crystal in hand");
    }
}

BlockState structure_part(const Field& field, std::string_view name) {
    const auto block = registry::find_block(field.bundle.schema.content_release, name).value();
    return BlockState::registered(registry::block(block).default_state);
}

CIRCUIT_TEST("swooping phantoms hit at their current size and break off around a cat") {
    for (auto game : games) for (int size : {0, 1, 4}) {
        Field field(game);
        const auto ready = field.step({PlayerPresence{player, feet}, PlayerMode{player, 0},
                                       place({56, 63, 8}, blocks::stone()), SetDayTime{18000}});
        for (bool scare : {false, true}) {
            auto state = ready;
            auto& enemy = ground_actor(state, EntityKind::phantom, {56.5, 65.2, 8.5});
            auto& gear = enemy.mob().edit_equipped();
            std::get<PhantomData>(gear.profile.data).size = size;
            auto& attack = gear.aim.edit();
            attack.target[0] = {player, true};
            attack.delay[0] = 1;
            if (scare) ground_actor(state, EntityKind::cat, {57.5, 64., 8.5}).mob().no_ai = true;
            field.open(state);
            const auto after = field.step();
            const auto& strikes = field.strict->events();
            const auto& body = after.overworld().entities.front();
            const auto& aim = body.mob().equipped().aim.read();
            require(!aim.swooping && aim.delay[0] && body.position != Vec3{56.5, 65.2, 8.5} &&
                    of_kind(strikes, TraceKind::phantom_swoop).size() == 1, "circle after the dive");
            require(of_kind(strikes, TraceKind::phantom_bite).size() == (scare ? 0u : 1u) &&
                    of_kind(strikes, TraceKind::cat_hiss).size() == (scare ? 1u : 0u) &&
                    after.players.front().avatar->living.health == (scare ? 20 : size ? 14 - size : 18),
                    "only a successful dive can bite");
            const auto next = field.step();
            field.open(after);
            require(field.step() == next, "orbit, direction and cooldown survive a hot restart");
        }
    }
}

CIRCUIT_TEST("guardian rays deal magic followed by the armored remainder, and lose sight behind a wall") {
    struct Shot {
        EntityKind kind;
        std::uint8_t difficulty;
        float hp;
    };
    for (auto game : games) {
        Field field(game);
        const auto start = field.step({PlayerPresence{player, feet}, PlayerMode{player, 0},
                                       place({56, 63, 8}, blocks::stone())});
        for (auto shot : {Shot{EntityKind::guardian, 2, 17.75f}, Shot{EntityKind::guardian, 3, 14.3975f},
                          Shot{EntityKind::elder_guardian, 2, 15.75f}, Shot{EntityKind::elder_guardian, 3, 11.3975f},
                          Shot{EntityKind::elder_guardian, 1, 16.9375f}}) {
            auto state = start;
            auto& slots = state.players.front().slots;
            slots[5] = ItemStack{items::diamond_helmet, 1};
            slots[6] = ItemStack{items::diamond_chestplate, 1};
            slots[7] = ItemStack{items::diamond_leggings, 1};
            slots[8] = ItemStack{items::diamond_boots, 1};
            auto& actor = ground_actor(state, shot.kind, {56.5, 64., 2.5});
            auto& aim = actor.mob().edit_equipped().aim.edit();
            aim.target[0] = {player, true};
            aim.delay[0] = 1;
            field.open(state);
            const auto after = field.step({SetDifficulty{shot.difficulty}});
            require(std::abs(after.players.front().avatar->living.health - shot.hp) < .0001f &&
                    of_kind(field.strict->events(), TraceKind::guardian_ray).size() == 1, "two contacts share immunity");
            field.open(state);
            const auto blocked = field.step({place({56, 64, 5}, blocks::stone()), place({56, 65, 5}, blocks::stone())});
            require(blocked.players.front().avatar->living.health == 20 &&
                    !blocked.overworld().entities.front().mob().equipped().aim.read().target[0], "occlusion cancels beam");
            aim.delay[0] = shot.kind == EntityKind::guardian ? 81 : 61;
            field.open(state);
            const auto charge = field.step();
            require(charge.players.front().avatar->living.health == 20 &&
                    of_kind(field.strict->events(), TraceKind::guardian_charge).size() == 1, "charge before ray");
        }
    }
}

CIRCUIT_TEST("elder fatigue uses the actor clock and excludes creative players") {
    for (auto game : games) for (std::uint8_t mode : {0, 1}) {
        Field field(game);
        auto state = field.step({PlayerPresence{player, feet}, PlayerMode{player, mode}});
        auto& elder = ground_actor(state, EntityKind::elder_guardian, {56.5, 64., 1.5});
        elder.tick_count = 1199 - elder.id.value;
        field.open(state);
        const auto after = field.step();
        auto effect = effects::id("mining_fatigue").value();
        auto top = living::amplifier(after.players.front().avatar->living, effect);
        require((mode ? !top : top == 2) &&
                of_kind(field.strict->events(), TraceKind::elder_curse).size() == (mode ? 0u : 1u),
                "fatigue III and game event only on application");
    }
}

CIRCUIT_TEST("slime summons bind the implicit health cap to the release on both engines") {
    for (auto game : games) for (const bool hot : {false, true}) {
        Field field(game);
        const auto kind = hot ? EntityKind::magma_cube : EntityKind::slime;
        const auto type = hot ? GroundSpecies::magma_cube : GroundSpecies::slime;
        for (std::uint8_t n : {1, 4, 8}) {
            SpawnGroundMob request{.species = type, .position = feet, .health = static_cast<float>(n * n),
                                   .no_ai = true, .no_gravity = true, .persistent = true,
                                   .slime_size = n, .implicit_health = true};
            const auto before = field.strict->dump().next_entity_id;
            (void)field.step({request});
            const auto turn = field.step();
            const auto& body = turn.overworld().entities.back();
            const float limit = field.bundle.protocol == 769 ? std::min(request.health, 20.f) : request.health;
            require(body.id.value == before && body.kind == kind && body.mob().slime.size == n &&
                    body.mob().health == limit && !body.mob().slime.jump_delay, "first living update clamps health");
            field.open(turn);
        }
    }
}

CIRCUIT_TEST("slime split is once on death turn twenty and survives a restart directly before it") {
    for (auto game : games) for (auto kind : {EntityKind::slime, EntityKind::magma_cube}) {
        Field field(game);
        const auto initial = field.step();
        for (std::uint8_t n : {1, 3, 4}) {
            auto seed = initial;
            auto& parent = ground_actor(seed, kind);
            parent.tick_count = 51;
            auto& m = parent.mob();
            m.slime.size = n;
            m.health = 0;
            m.death_time = 18;
            m.no_ai = m.silent = m.glowing = m.invulnerable = m.left_handed = true;
            field.open(seed);
            const auto waiting = field.step();
            require(waiting.overworld().entities.size() == 1 &&
                    waiting.overworld().entities.front().mob().death_time == 19, "parent remains until its last turn");
            const auto next = field.step();
            const auto events = field.strict->events();
            const auto& children = next.overworld().entities;
            require(n == 1 ? children.empty() : children.size() >= 2 && children.size() <= 4,
                    "only the larger sizes split with mob loot disabled");
            for (std::size_t i = 0; i < children.size(); ++i) {
                const auto& child = children[i];
                const auto& c = child.mob();
                const auto offset = .52f * n * .25f;
                const Vec3 point{feet.x + (i & 1 ? offset : -offset), feet.y + .5, feet.z + (i & 2 ? offset : -offset)};
                require(child.kind == kind && child.id.value == seed.next_entity_id + i && child.uuid != parent.uuid &&
                        child.position == point && c.slime.size == n / 2 && c.health == (n / 2) * (n / 2) &&
                        c.persistent && c.no_ai && c.no_gravity && c.silent && c.left_handed && c.invulnerable &&
                        !c.glowing && !c.death_time && !c.player_credit, "new identities, quarter offsets and traits");
            }
            field.open(waiting);
            require(field.step() == next && field.strict->events() == events, "child order, motion and UUIDs repeat");
            field.open(next);
            require(field.step().overworld().entities.size() == children.size(), "no second split after recovery");
        }
    }
}

CIRCUIT_TEST("shulkers attach, open, shoot, lose a creative target and allow missile interception") {
    for (auto game : games) {
        Field f(game);
        const auto start = f.step({PlayerPresence{player, feet}, PlayerMode{player, 0},
                                  place({56, 63, 8}, blocks::stone()), place({57, 64, 4}, blocks::stone())});
        auto placed = start;
        auto& actor = ground_actor(placed, EntityKind::shulker, {56.25, 64.25, 4.75});
        actor.mob().activity.target = player;
        const auto id = actor.id;
        const auto before = actor.uuid;
        f.open(placed);
        auto opened = f.step();
        const auto& a = opened.overworld().entities.front();
        const auto& gear = a.mob().equipped();
        const auto& data = std::get<ShulkerData>(gear.profile.data);
        require(a.position == Vec3{56.5, 64., 4.5} && data.face == 5 && data.peek == 100 &&
                gear.aim.read().opening == .05f && gear.aim.read().target[0].identity == player,
                "snap and attach east while the opposite side expands");
        opened.level(level).entities.front().mob().edit_equipped().aim.edit().delay[0] = 1;
        f.open(opened);
        const auto fired = f.step();
        const auto& actors = fired.overworld().entities;
        const auto shot = std::ranges::find(actors, EntityKind::shulker_bullet, &Entity::kind);
        require(shot != actors.end() && shot->fireball().owner == before &&
                shot->fireball().guidance.read().target == player &&
                std::ranges::count(f.strict->events(), TraceKind::shulker_shoot, &TraceRecord::kind) == 1,
                "aim and owner survive recovery");
        f.open(opened);
        require(f.step() == fired, "same shot after restart");
        const auto broken = f.step({PlayerAttackAnimal{player, shot->id, 30}, PlayerMode{player, 1}});
        const auto& rest = broken.overworld().entities;
        require(rest.size() == 1 && rest.front().id == id && !rest.front().mob().equipped().aim.read().target[0] &&
                !std::get<ShulkerData>(rest.front().mob().equipped().profile.data).peek &&
                std::get<ShulkerData>(rest.front().mob().equipped().profile.data).covered &&
                std::ranges::count(f.strict->events(), TraceKind::bullet_broken, &TraceRecord::kind) == 1,
                "one hand strike, no stale target");
    }
}

CIRCUIT_TEST("a shulker bullet cannot duplicate a closed or trapped parent") {
    for (auto game : games) for (bool closed : {false, true}) {
        Field f(game);
        auto saved = f.step({place({56, 63, 8}, blocks::stone())});
        auto& parent = ground_actor(saved, EntityKind::shulker);
        auto& s = std::get<ShulkerData>(parent.mob().edit_equipped().profile.data);
        s.peek = closed ? 0 : 100;
        s.color = 5;
        auto& missile = saved.level(level).entities.emplace_back(EntityKind::shulker_bullet);
        missile.position = {56.5, 64.45, 9.55};
        missile.velocity = {0., 0., -1.1};
        missile.assign_spawn_id({saved.next_entity_id++});
        missile.uuid = {39, missile.id.value};
        missile.fireball().launched = missile.fireball().left_owner = true;
        f.open(saved);
        const auto result = f.step();
        const auto& bodies = result.overworld().entities;
        require(bodies.size() == 1 && bodies.front().kind == EntityKind::shulker &&
                bodies.front().position == feet && bodies.front().mob().health == 26.f,
                "fresh Peek=0 has no armor modifier and duplication requires a new attachment site");
    }
}

CIRCUIT_TEST("wither heads retain independent clocks and discard allied, missing or obscured targets") {
    for (auto game : games) {
        Field f(game);
        auto state = f.step();
        const auto source = ground_actor(state, EntityKind::wither).uuid;
        auto& target = ground_actor(state, EntityKind::iron_golem, {56.5, 64., 2.5});
        target.mob().no_ai = true;
        const auto key = target.uuid;
        const auto& heads = [](const WorldDump& d) -> const auto& {
            return d.overworld().entities.front().mob().equipped().aim.read();
        };
        f.open(state);
        auto locked = f.step();
        for (auto t : heads(locked).target) require(t.mob() == key, "three UUID targets");
        require(locked.overworld().entities.size() == 2, "lateral acquisition does not fire");
        auto& actor = locked.level(level).entities.front();
        actor.mob().edit_equipped().aim.edit().delay = {1, 1, 1};
        f.open(locked);
        const auto armed = f.step();
        require(std::ranges::count_if(armed.overworld().entities, [=](const Entity& e) {
            return e.kind == EntityKind::wither_skull && e.fireball().owner == source && e.velocity.z < 0.;
        }) == 3 && heads(armed).delay[0] == 40 && heads(armed).delay[1] >= 40 &&
            heads(armed).delay[2] >= 40, "simultaneous shots survive entity storage growth");
        f.open(locked);
        require(f.step() == armed, "identical shot origins, motion and new timers after restart");
        for (int cause = 0; cause != 3; ++cause) {
            auto blocked = locked;
            std::vector<CommandBody> inputs;
            if (cause == 0) {
                auto image = blocked.scores.image();
                auto& team = image.teams["blue"];
                team.display.text = "Blue";
                team.members = {source.text(), key.text()};
                blocked.scores = circuit::gameplay::ScoreSnapshot(image);
            } else if (cause == 1) blocked.level(level).entities.pop_back();
            else for (int y = 64; y < 69; ++y) inputs.push_back(place({56, y, 5}, blocks::stone()));
            f.open(blocked);
            const auto lost = f.step(std::move(inputs));
            for (auto t : heads(lost).target) require(!t, "outdated aim cleared");
            require(lost.overworld().entities.size() == blocked.overworld().entities.size(), "no mistaken shot");
        }
    }
}

CIRCUIT_TEST("a stray wither skull deals five magic damage and only its blast pushes the player") {
    for (auto game : games) {
        Field f(game);
        auto state = f.step({PlayerPresence{player, feet}, PlayerMode{player, 0}, place({56, 63, 8}, blocks::stone()),
                             SetPlayerSlot{player, 6, {items::by_name("minecraft:iron_chestplate").value(), 1}}});
        auto& skull = Field::add(state, {54.5, 64.5, 8.5});
        skull.set_kind(EntityKind::wither_skull);
        skull.velocity.x = 2.2;
        f.open(state);
        f.step();
        const auto log = f.strict->events();
        const auto src = std::ranges::find(log, TraceKind::skull_source, &TraceRecord::kind);
        require(src != log.end() && log.end() - src >= 2 && src[1].kind == TraceKind::player_hurt &&
                !(src[1].c & hurt_event::impulse) && of_kind(log, TraceKind::player_blast).size() == 1,
                "a horizontal hit has no extra knockback before the radial impulse");
        require(std::ranges::equal(f.strict->criteria(), f.oracle->criteria()), "same magic attribution");
        const auto facts = f.strict->criteria();
        const auto hit = std::ranges::find(facts, "minecraft:entity_hurt_player", &Criterion::trigger);
        require(hit != facts.end() && hit->damage == "minecraft:magic" && hit->taken == 5.f &&
                hit->type.empty() && hit->direct.empty(), "unattributed magic bypasses armor");
    }
}

CIRCUIT_TEST("a skull blast keeps the projectile and its living shooter separate in player damage criteria") {
    for (auto game : games) for (bool owned : {false, true}) {
        Field f(game);
        auto state = f.step({PlayerPresence{player, feet}, PlayerMode{player, 0},
                             place({56, 63, 8}, blocks::stone()), place({56, 64, 10}, blocks::stone())});
        circuit::entity::Uuid shooter{};
        if (owned) {
            auto& boss = ground_actor(state, EntityKind::wither, {56.5, 64., 1.5});
            boss.mob().no_ai = true;
            shooter = boss.uuid;
        }
        auto& skull = Field::add(state, {56.5, 64.5, 9.5});
        skull.set_kind(EntityKind::wither_skull);
        skull.fireball().owner = shooter;
        skull.velocity.z = 1.;
        f.open(state);
        f.step();
        require(std::ranges::equal(f.strict->criteria(), f.oracle->criteria()), "same blast attribution");
        const auto facts = f.strict->criteria();
        const auto hurt = std::ranges::find(facts, "minecraft:entity_hurt_player", &Criterion::trigger);
        require(hurt != facts.end() && hurt->player == player && hurt->direct == "minecraft:wither_skull" &&
                hurt->damage == (owned ? "minecraft:player_explosion" : "minecraft:explosion") &&
                hurt->type == (owned ? "minecraft:wither" : ""), "a wall hit leaves only the radial wound");
    }
}

CIRCUIT_TEST("wither charge survives recovery, respects NoAI and explodes only at the transition") {
    for (auto game : games) {
        Field f(game);
        auto state = f.step();
        auto& boss = ground_actor(state, EntityKind::wither);
        boss.mob().health = 100;
        boss.mob().no_ai = true;
        std::get<WitherData>(boss.mob().edit_equipped().profile.data).invulnerable = 2;
        const auto charge = [](const WorldDump& s) {
            return std::get<WitherData>(s.overworld().entities.front().mob().equipped().profile.data).invulnerable;
        };
        f.open(state);
        auto still = f.step();
        require(charge(still) == 2, "NoAI suspends construction");
        auto& active = still.level(level).entities.front();
        active.mob().no_ai = false;
        active.tick_count = 9;
        f.open(still);
        const auto almost = f.step();
        require(charge(almost) == 1 && almost.overworld().entities.front().mob().health == 110, "tenth turn heal");
        const auto normal = f.step();
        const auto events = f.strict->events();
        require(charge(normal) == 0 && std::ranges::count(events, TraceKind::wither_spawn, &TraceRecord::kind) == 1 &&
                std::ranges::count(events, TraceKind::explosion, &TraceRecord::kind) == 1 &&
                std::ranges::count(events, TraceKind::wither_blast_source, &TraceRecord::kind) == 1,
                "one explosion with mobGriefing off");
        f.open(almost);
        require(f.step() == normal && f.strict->events() == events, "same final charge turn after recovery");
        f.open(normal);
        require(charge(f.step()) == 0 &&
                std::ranges::none_of(f.strict->events(), [](const auto& e) { return e.kind == TraceKind::explosion; }),
                "never replay the burst");
    }
}

CIRCUIT_TEST("snow columns respond to head writes but command-placed skulls remain on the pedestal") {
    constexpr BlockPos foot{56, 64, 8}, row{56, 65, 8}, head{56, 66, 8};
    for (auto game : games) {
        Field field(game);
        const auto initial = field.step();
        const auto snow = structure_part(field, "snow_block");
        for (auto name : {"carved_pumpkin", "jack_o_lantern"}) {
            field.open(initial);
            const auto pumpkin = structure_part(field, name);
            const auto ready = field.step({place(foot, snow), place(row, snow)});
            const auto built = field.step({place(head, pumpkin)});
            // Without the command's own number, which differs in a replay.
            const auto applied = [&] {
                auto events = field.strict->events();
                for (auto& e : events) if (e.kind == TraceKind::command_applied) e.a = 0;
                return events;
            };
            const auto events = applied();
            const auto receipt = std::ranges::find(events, TraceKind::snow_golem_built, &TraceRecord::kind);
            require(receipt != events.end() && receipt - events.begin() >= 6 &&
                    golem_assembly({&receipt[-6], 7}) && !receipt->b && !receipt->c,
                    "only three ordered cues for the snow column");
            const auto born = field.strict->appearance(level, {receipt->a});
            require(born && born->kind == EntityKind::snow_golem && !born->mob().player_created &&
                    born->mob().health == 4 && born->position == Vec3{56.5, 64.05, 8.5} &&
                    state_at(built, head).is_air() && state_at(built, row).is_air() && state_at(built, foot).is_air(),
                    "spawn at base, no iron golem flag and no drops");
            field.open(ready);
            require(field.step({place(head, pumpkin)}) == built && applied() == events,
                    "replay of construction preserves ordering");
        }
        const auto pumpkin = structure_part(field, "carved_pumpkin");
        for (auto up : all_directions) {
            const auto block = foot.relative(up);
            const auto cap = foot.relative(up, 2);
            field.open(initial);
            field.step({place(foot, snow), place(block, snow), place(cap, pumpkin)});
            const auto& stream = field.strict->events();
            const auto found = std::ranges::find(stream, TraceKind::snow_golem_built, &TraceRecord::kind);
            require(found != stream.end() && found - stream.begin() >= 6 && found->pos == foot &&
                    golem_assembly({&found[-6], 7}), "column points along any of six faces");
        }
        const auto soil = structure_part(field, "soul_soil");
        const auto sand = structure_part(field, "soul_sand");
        const auto skull = structure_part(field, "wither_skeleton_skull");
        for (auto axis : {Direction::east, Direction::south}) {
            field.open(initial);
            const auto idle = field.step({place(foot, soil), place(row, sand),
                place(row.relative(axis), sand), place(row.relative(axis, -1), soil),
                place(head.relative(axis), skull), place(head.relative(axis, -1), skull), place(head, skull)});
            require(idle.overworld().entities.empty() && state_at(idle, head) == skull,
                    "placing a skull by command has no item placement callback");
        }
    }
}

CIRCUIT_TEST("killing the Wither during construction leaves one Nether Star across recovery") {
    // clicks.txt counts drops after killing the boss built with the last skull.
    constexpr BlockPos foot{56, 64, 5}, row{56, 65, 5}, head{56, 66, 5};
    for (auto game : games) for (bool creative : {false, true}) {
        Field field(game);
        const auto sand = structure_part(field, "soul_sand");
        const auto skull = structure_part(field, "wither_skeleton_skull");
        const PlayerUse use{.player = player, .slot = 36, .pos = row, .face = Direction::up,
                            .survival = !creative, .reach = 3, .free = 3, .cursor_y = 1.f, .yaw = 180.f};
        const auto built = field.step({SetDifficulty{1}, SetGameRule{"doMobLoot", 1},
            PlayerPresence{player, feet}, PlayerMode{player, static_cast<std::uint8_t>(creative)},
            place(foot.relative(Direction::down), blocks::stone()), place(foot, sand), place(row, sand),
            place(row.relative(Direction::east), sand), place(row.relative(Direction::west), sand),
            place(head.relative(Direction::east), skull), place(head.relative(Direction::west), skull),
            SetPlayerSlot{player, 36, {items::wither_skeleton_skull, 1}}, use});
        require(built.overworld().entities.size() == 1 && built.players.front().slots[36].count == creative,
                "last skull builds one boss and is spent only in survival");
        const auto& boss = built.overworld().entities.front();
        require(boss.kind == EntityKind::wither && std::get<WitherData>(boss.mob().equipped().profile.data).invulnerable,
                "still charging");
        StoredPlacement kill{foot, foot, 0, false, {}, {}};
        kill.return_only = true;
        kill.actors.push_back({boss.id, boss.uuid.high, boss.uuid.low, level});
        field.open(built);
        const auto dying = field.step({kill});
        const auto star = [](const Entity& e) {
            return e.kind == EntityKind::item && e.item().stack == ItemStack{items::nether_star, 1};
        };
        require(std::ranges::count_if(dying.overworld().entities, star) == 1, "one star at death");
        field.open(dying);
        WorldDump after;
        for (int i = 0; i < 20; ++i) {
            after = field.step();
            require(of_kind(field.strict->events(), TraceKind::explosion).empty(), "death cancels the burst");
        }
        require(after.overworld().entities.size() == 1 && star(after.overworld().entities.front()),
                "only the original drop remains");
    }
}

CIRCUIT_TEST("iron golem assembly consumes a complete axis only when the head arrives last") {
    constexpr BlockPos foot{56, 64, 8}, row{56, 65, 8}, head{56, 66, 8};
    for (auto game : games) {
        Field field(game);
        const auto iron = structure_part(field, "iron_block");
        const auto start = field.step();
        for (auto axis : {Direction::east, Direction::south}) {
            field.open(start);
            const auto ready = field.step({place(foot, iron), place(row, iron),
                place(row.relative(axis), iron), place(row.relative(axis, -1), iron)});
            require(ready.overworld().entities.empty(), "iron without a head");
            for (const auto cap : {"carved_pumpkin", "jack_o_lantern"}) {
                const auto pumpkin = structure_part(field, cap);
                for (int corner : {-1, 1}) {
                    field.open(ready);
                    const auto bad = field.step({place(foot.relative(axis, corner), blocks::stone()), place(head, pumpkin)});
                    require(bad.overworld().entities.empty() && state_at(bad, foot) == iron &&
                            state_at(bad, head) == pumpkin, "blocked lower corner leaves every part in place");
                }
                field.open(ready);
                const auto full = field.step({place(head, pumpkin)});
                const auto events = field.strict->events();
                const auto receipt = std::ranges::find(events, TraceKind::iron_golem_built, &TraceRecord::kind);
                require(receipt != events.end() && receipt - events.begin() >= 12 &&
                        golem_assembly({&receipt[-12], 13}) && !receipt->b && !receipt->c,
                        "nine ordered cues before the automatic build");
                require(full.overworld().entities.size() == 1 && state_at(full, head).is_air() &&
                        state_at(full, row).is_air() && state_at(full, foot).is_air() &&
                        state_at(full, row.relative(axis)).is_air() && state_at(full, row.relative(axis, -1)).is_air(),
                        "one actor and no broken-block drops");
                const auto body = field.strict->appearance(level, {receipt->a});
                require(body && body->kind == EntityKind::iron_golem && body->mob().player_created &&
                        body->mob().health == 100 && body->position == Vec3{56.5, 64.05, 8.5} &&
                        body->velocity == Vec3{}, "the constructed golem starts at the pedestal");
            }
        }
    }
}

CIRCUIT_TEST("silverfish wake radius uses separate vertical and horizontal limits and both drop rules") {
    constexpr BlockPos at{56, 64, 8};
    for (auto game : games) {
        Field field(game);
        const auto infected = structure_part(field, "infested_stone_bricks");
        const auto host = structure_part(field, "stone_bricks");
        auto start = field.step({ticket(12, {4, 0}, 0)});
        start = field.step();
        auto& bug = ground_actor(start, EntityKind::silverfish);
        bug.mob().wake_ticks = 1;
        for (const BlockPos offset : {BlockPos{10, 5, 0}, BlockPos{11, 5, 0}, BlockPos{10, 6, 0}}) {
            const bool inside = offset.x == 10 && offset.y == 5;
            const BlockPos pos{at.x + offset.x, at.y + offset.y, at.z};
            for (const auto grief : {false, true}) for (const auto drops : {false, true}) {
                field.open(start);
                const auto end = field.step({SetGameRule{"mobGriefing", grief}, SetGameRule{"doTileDrops", drops},
                                             place(pos, infected)});
                const bool born = inside && grief && drops;
                const auto events = field.strict->events();
                const auto smoke = std::ranges::find(events, TraceKind::silverfish_smoke, &TraceRecord::kind);
                require(state_at(end, pos) == (!inside ? infected : grief ? blocks::air() : host) &&
                        end.overworld().entities.size() == 1u + born && (smoke != events.end()) == born &&
                        !end.overworld().entities.front().mob().wake_ticks, "host restoration, break or no change");
                if (born) require(smoke - events.begin() >= 3 && structure_appearance({&smoke[-3], 4}) &&
                                  smoke->pos == pos && smoke->a != bug.id.value, "new silverfish gets its own smoke");
                field.open(start);
                require(field.step({SetGameRule{"mobGriefing", grief}, SetGameRule{"doTileDrops", drops},
                                    place(pos, infected)}) == end, "same call after a warm restart");
            }
        }
    }
}

CIRCUIT_TEST("a nectar carrier folds into one resident, across restart and a blocked exit") {
    for (const auto game : games) {
        Field f(game);
        const BlockPos cell{56,64,8};
        const auto nest = structure_part(f, "bee_nest");
        auto state = f.step({place(cell,nest), place(cell.relative(Direction::north),blocks::stone())});
        auto& actor = ground_actor(state,EntityKind::bee,{56.5,64.3,9.5});
        const auto previous = actor.uuid;
        auto& b = wildlife::as<wildlife::Bee>(actor.mob().edit_equipped().profile);
        b.nectar = b.has_hive = b.has_flower = true;
        b.hive = cell;
        b.flower = {55,64,9};
        actor.mob().health = 7.f;
        actor.mob().tags = *EntityTags::make({"mount"});
        f.open(state);
        state = f.step();
        const auto* box = block_entity_at(state,cell);
        require(box && box->hive && box->hive->bees.size() == 1 && state.overworld().entities.empty() &&
                box->hive->bees.front().minimum == 2400 && box->hive->bees.front().nectar &&
                box->hive->flower == BlockPos{55,64,9}, "one copy in the hive");
        auto& saved = state.level(level).block_entities.at(0).second.hive.edit().bees.front();
        saved.ticks = 2401;
        saved.age = -204;
        f.open(state);
        const auto held = f.step();
        require(block_entity_at(held,cell)->hive->bees.front().ticks == 2402 &&
                held.overworld().entities.empty(), "blocked door still ages the resident");
        const auto leave = [&] { return f.step({place(cell.relative(Direction::north), blocks::air())}); };
        const auto out = leave();
        require(block_entity_at(out,cell)->hive->bees.empty() && out.overworld().entities.size() == 1 &&
                !block_notation(state_at(out,cell)).contains("honey_level=0"), "deposit on normal exit");
        const auto& bee = out.overworld().entities.front();
        const auto& profile = bee.mob().equipped().profile;
        require(bee.uuid != previous && bee.mob().health == 7.f && profile.age == 0 &&
                bee.mob().tags.values().size() == 1 && bee.mob().tags.values().front() == "mount" && !wildlife::as<wildlife::Bee>(profile).nectar,
                "new identity with original resident data");
        f.open(held);
        require(leave() == out, "stable release across restart");
    }
}

CIRCUIT_TEST("hive release waits until the starting counter exceeds the minimum") {
    for (const auto game : games) {
        Field f(game);
        const BlockPos cell{56,64,8};
        SetBlock put{cell,structure_part(f,"beehive").raw(),{},true};
        put.hive.edit().bees.emplace_back().ticks = 599;
        auto first = f.step({put});
        auto next = f.step();
        require(block_entity_at(first,cell)->hive->bees.at(0).ticks == 600 &&
                block_entity_at(next,cell)->hive->bees.at(0).ticks == 601 &&
                put.hive->bees.at(0).ticks == 599, "command snapshot and two resident ticks remain independent");
        const auto out = f.step();
        require(out.overworld().entities.size() == 1 && block_entity_at(out,cell)->hive->bees.empty() &&
                state_at(out,cell).raw() == put.state, "dry exit");
    }
}

CIRCUIT_TEST("an armadillo rolls, stays protected while opening, then resumes normal damage") {
    using circuit::gameplay::detail::wound_hostile_mob;
    for (const auto game : games) {
        Field f(game);
        auto state = f.step({place({56,63,8},blocks::stone())});
        auto& actor = ground_actor(state,EntityKind::armadillo);
        auto& a = wildlife::as<wildlife::Armadillo>(actor.mob().edit_equipped().profile);
        a.startled = true;
        a.gaze = 162;
        f.open(state);
        for (int tick = 1; tick <= 81; ++tick) {
            const auto post = f.step();
            const auto& mob = post.overworld().entities.front();
            const auto& shell = wildlife::as<wildlife::Armadillo>(mob.mob().equipped().profile);
            const auto stage = tick < 12 ? 1 : tick < 51 ? 2 : tick < 81 ? 3 : 0;
            require(shell.state == stage && shell.danger == 80 - tick && shell.gaze == 162 - tick,
                    "stock turn boundary and independent memories");
            if (tick == 1 || tick == 12 || tick == 51 || tick == 81) {
                const auto cue = tick == 1 ? TraceKind::armadillo_roll : tick == 12 ? TraceKind::armadillo_land :
                                 tick == 51 ? TraceKind::armadillo_open : TraceKind::armadillo_idle;
                require(of_kind(f.strict->events(),cue).size() == 1, "one audible transition");
                for (float n : {1.f,2.f,4.f}) {
                    auto copy = mob;
                    const auto hp = mob.mob().health;
                    require(wound_hostile_mob(copy,n,false) && copy.mob().hurt_time == 10 &&
                            copy.mob().health == hp - (stage ? (n - 1.f) * .5f : n),
                            "even a fully absorbed hit has a hurt timer");
                }
            }
            if (tick == 5 || tick == 49 || tick == 63) f.open(post);
        }
    }
}

CIRCUIT_TEST("a ram at a horn-breaking block removes at most one horn and uses the screaming tag") {
    for (const auto game : games) for (bool sharp : {false,true}) for (bool loud : {false,true}) {
        Field f(game);
        const auto stone = registry::find_block(f.bundle.schema.content_release,"stone").value();
        auto data = std::make_shared<GameData>();
        if (sharp) data->block_tags["minecraft:snaps_goat_horn"] = {stone};
        data->goat_horns[loud].push_back(ComponentPatch{});
        f.options.data = data;
        auto s = f.step({place({56,63,8},blocks::stone()), place({57,64,8},blocks::stone())});
        auto& goat = ground_actor(s,EntityKind::goat);
        goat.on_ground = true;
        auto& g = wildlife::as<wildlife::Goat>(goat.mob().edit_equipped().profile);
        g.left = g.right = true;
        g.screaming = loud;
        g.mode = wildlife::Goat::charging;
        g.start = {54,64,8};
        g.target = {61,64,8};
        g.foe = {55,221};
        g.jump = 1200;
        f.open(s);
        const auto post = f.step();
        const auto& living = post.overworld().entities.front();
        const auto& after = wildlife::as<wildlife::Goat>(living.mob().equipped().profile);
        require(after.jump == 1199 && after.screaming == loud && (after.left != after.right) == sharp,
                "only the designated collision can detach a horn");
        require(post.overworld().entities.size() == (sharp ? 2u : 1u), "one instrument drop at most");
        if (sharp) {
            require(!after.active() && after.ram >= (loud ? 100 : 600) && after.ram <= (loud ? 300 : 6000) &&
                    post.overworld().entities.back().item().stack.item == items::goat_horn &&
                    of_kind(f.strict->events(),TraceKind::goat_lift).size() == 1 &&
                    of_kind(f.strict->events(),TraceKind::goat_horn).size() == 1, "impact, cooldown and handoff");
        }
        f.open(s);
        require(f.step() == post, "stable horn side, instrument and motion on restart");
    }
}

CIRCUIT_TEST("rabbits nibble one stage from mature carrots only while mob griefing is allowed") {
    for (auto game : games) for (int grief : {0,1}) for (int age : {6,7}) {
        Field f(game);
        const auto block = registry::find_block(f.bundle.schema.content_release,"carrots").value();
        const auto carrots = [block](int age) {
            const std::array props{registry::Property{"age",std::to_string(age)}};
            return BlockState::registered(registry::state_of(block,props).value());
        };
        const BlockPos plot{56,64,8};
        auto s = f.step({place({56,63,8},structure_part(f,"farmland")),place(plot,carrots(age)),
                         SetGameRule{"mobGriefing",grief}});
        auto& bunny = ground_actor(s,EntityKind::rabbit);
        bunny.on_ground = true;
        f.open(s);
        const auto post = f.step();
        const bool nibbled = grief && age == 7;
        const auto& rabbit = wildlife::as<wildlife::Rabbit>(post.overworld().entities.front().mob().equipped().profile);
        require(state_at(post,plot) == carrots(age - nibbled) && rabbit.carrot_ticks == (nibbled ? 40 : 0) &&
                of_kind(f.strict->events(),TraceKind::rabbit_nibble).size() == unsigned(nibbled),
                "maturity, permission, one bite and a fresh cooldown");
        f.open(s);
        require(f.step() == post,"same crop and forage state after reopening");
    }
}

CIRCUIT_TEST("panda courtship checks for bamboo and recessive genes require both copies") {
    wildlife::Panda gene;
    for (auto main : {4,5}) for (auto hidden : {0,4,5}) {
        gene.main = main;
        gene.hidden = hidden;
        require(gene.personality() == (main == hidden ? main : 0), "recessive coat or constitution");
    }
    for (auto game : games) for (bool available : {false,true}) {
        Field f(game);
        auto s = f.step({place({55,63,8},blocks::stone()),place({57,63,8},blocks::stone()),
                         place({58,63,8},structure_part(f,"dirt")),
                         place({58,64,8},available ? structure_part(f,"bamboo") : blocks::air())});
        for (double x : {55.5,57.5}) {
            auto& bear = ground_actor(s,EntityKind::panda,{x,64.,8.5});
            bear.on_ground = true;
            bear.mob().edit_equipped().profile.love = 600;
        }
        f.open(s);
        const auto post = f.step();
        for (const auto& e : post.overworld().entities) {
            const auto& a = e.mob().equipped();
            require((a.mate.value != 0) == available &&
                    (wildlife::as<wildlife::Panda>(a.profile).unhappy > 0) != available,
                    "one nearby bamboo plant permits pairing");
        }
    }
}

CIRCUIT_TEST("sniffer seed release uses tagged ground and a named sequence even without griefing or mob loot") {
    for (auto game : games) for (int mode : {0,1,2}) {
        Field f(game);
        const BlockPos where{58,63,8};
        auto tags = std::make_shared<GameData>();
        if (mode) tags->block_tags["minecraft:sniffer_diggable_block"] = {
            registry::find_block(f.bundle.schema.content_release,"dirt").value()};
        f.options.data = tags;
        auto s = f.step({place({56,63,8},blocks::stone()),place(where,structure_part(f,"dirt"))});
        auto& nose = ground_actor(s,EntityKind::sniffer);
        nose.on_ground = true;
        auto& brain = wildlife::as<wildlife::Sniffer>(nose.mob().edit_equipped().profile);
        brain.goal = where;
        brain.state = wildlife::Sniffer::digging;
        brain.remaining = 50;
        brain.drop_at = 1;
        brain.release = 1;
        brain.explored = {{mode == 2 ? DimensionId::overworld : DimensionId::the_nether,where}};
        f.open(s);
        const auto post = f.step();
        const auto& level = post.overworld();
        const bool drop = mode == 1;
        require(level.entities.size() == (drop ? 2u : 1u) && level.sequences.size() == unsigned(drop) &&
                of_kind(f.strict->events(),TraceKind::sniffer_drop).size() == unsigned(drop) &&
                state_at(post,where) == state_at(s,where), "one gift, only at an unexplored eligible cell");
        if (drop) {
            const auto stack = level.entities.back().item().stack;
            require((stack.item == items::torchflower_seeds || stack.item == items::pitcher_pod) &&
                    stack.count == 1 && level.sequences.front().first == "minecraft:gameplay/sniffer_digging",
                    "a single roll in the sniffer gift sequence");
            const auto next = f.step();
            require(next.overworld().sequences == level.sequences && next.overworld().entities.size() == 2,
                    "a second tick cannot dispense the same reward twice");
        }
        f.open(s);
        require(f.step() == post, "rewind restores the reward stream and release timer");
    }
}

CIRCUIT_TEST("rising sniffers retain the latest twenty sites with dimension keys") {
    for (auto game : games) {
        Field f(game);
        auto s = f.step({place({56,63,8},blocks::stone())});
        auto& nose = ground_actor(s,EntityKind::sniffer);
        auto& brain = wildlife::as<wildlife::Sniffer>(nose.mob().edit_equipped().profile);
        brain.goal = {57,63,8};
        brain.cooldown = 9561;
        brain.remaining = 1;
        brain.state = wildlife::Sniffer::rising;
        for (int x = 0; x < 20; ++x) brain.explored.push_back({DimensionId::the_nether,{x,30,1}});
        f.open(s);
        const auto post = f.step();
        const auto& b = wildlife::as<wildlife::Sniffer>(post.overworld().entities.front().mob().equipped().profile);
        require(b.cooldown == 9560 && b.state == wildlife::Sniffer::happy &&
                b.explored.size() == 20 && b.explored.front() == VillageSite{DimensionId::overworld,{57,63,8}} &&
                b.explored.back().position.x == 18,"newest site comes first, oldest expires");
    }
}

CIRCUIT_TEST("wandering traders suspend their departure during a sale and keep spent stock without a career") {
    for (auto game : games) {
        Field f(game);
        auto state = f.step({PlayerPresence{player,feet},PlayerMode{player,0},place({56,63,8},blocks::stone()),
                             place({56,63,9},blocks::stone())});
        state.players.at(0).slots[hotbar_first] = {items::emerald,2};
        auto& seller = ground_actor(state,EntityKind::wandering_trader,{56.5,64.,9.5});
        seller.mob().no_ai = true;
        auto& trader = wildlife::as<wildlife::WanderingTrader>(seller.mob().edit_equipped().profile);
        trader.despawn = 2;
        seller.edit_resident().profile.offers.push_back({{items::emerald,2},{},{items::bread,1},0,1,10,0,0,.05f,false});
        f.open(state);
        const auto opened = f.step({PlayerVisit{player,seller.id,0}});
        require(opened.players.front().merchant.read().target == seller.id, "ordinary visit opens the trader window");
        using Action = PlayerMerchant::Action;
        const auto paid = f.step({PlayerMerchant{player,seller.id,Action::select}});
        const PlayerMerchant take{player,seller.id,Action::click,0,0,1,2};
        const auto after = f.step({take,take});
        const auto& actor = after.overworld().entities.front();
        const auto& market = actor.resident();
        require(market.profile.offers.front().uses == 1 && !market.profile.data.xp && market.gossips.empty() &&
                !market.promotion && wildlife::as<wildlife::WanderingTrader>(actor.mob().equipped().profile).despawn == 2 &&
                std::ranges::count_if(after.players.front().slots,[](const auto& s) {
                    return s.item == items::bread && s.count == 1;
                }) == 1,"single sale, frozen departure, no promotion or reputation");
        f.open(paid);
        require(f.step({take,take}) == after, "escrow and stock replay together");
        const auto leaving = f.step({PlayerMerchant{player,seller.id,Action::close}});
        require(!leaving.players.front().merchant.read().open() && leaving.overworld().entities.size() == 1 &&
                f.step().overworld().entities.empty(), "departure resumes on close");
    }
}

CIRCUIT_TEST("a wandering trader retains the correct purchasing and selling pools for its release") {
    for (auto game : games) for (bool rebalance : {false,true}) {
        Field f(game);
        auto data = std::make_shared<GameData>();
        data->trade_rebalance = rebalance;
        f.options.data = data;
        auto state = f.step({place({56,63,8},blocks::stone())});
        auto& seller = ground_actor(state,EntityKind::wandering_trader);
        seller.mob().no_ai = true;
        f.open(state);
        const auto post = f.step();
        const auto& offers = post.overworld().entities.front().resident().profile.offers;
        const bool before = f.bundle.protocol == 769;
        const bool expanded = !before || rebalance;
        require(offers.size() == (expanded ? 9u : 6u),"six or nine quotes");
        for (std::size_t i = 0; i < offers.size(); ++i) {
            const auto& trade = offers[i];
            if (expanded && i < 2)
                require(trade.sell.item == items::emerald && trade.max_uses == (before ? 1 : 2),
                        "two purchases with release-specific limits");
            else require(trade.buy.item == items::emerald,"merchandise for emeralds");
            require(trade.valid() && !trade.uses,"fresh usable stock");
        }
        f.open(post);
        const auto next = f.step();
        require(next.overworld().entities.front().resident().profile.offers == offers, "stock is not rerolled");
    }
}

CIRCUIT_TEST("the departure of a leashed trader llama follows its merchant's remaining time") {
    for (auto game : games) for (std::int32_t prior : {5,48000}) {
        Field field(game);
        auto state = field.step({place({56,63,8},blocks::stone()),place({57,63,8},blocks::stone())});
        auto& seller = ground_actor(state,EntityKind::wandering_trader);
        seller.mob().no_ai = true;
        const auto id = seller.uuid;
        wildlife::as<wildlife::WanderingTrader>(seller.mob().edit_equipped().profile).despawn = 27;
        auto& llama = ground_actor(state,EntityKind::trader_llama,{57.5,64.,8.5});
        llama.mob().no_ai = true;
        std::get<MountData>(llama.mob().edit_equipped().profile.data).despawn = prior;
        require(llama.set_leash(Leash{id}), "the travelling pair starts leashed");
        field.open(state);
        const auto after = field.step();
        const auto& entities = after.overworld().entities;
        require(entities.size() == 2 && entities.back().leash() &&
                wildlife::as<wildlife::WanderingTrader>(entities.front().mob().equipped().profile).despawn == 26 &&
                std::get<MountData>(entities.back().mob().equipped().profile.data).despawn == 25,
                "the holder's timer overrides both a shorter and a longer individual delay");
    }
}

CIRCUIT_TEST("a mounted frame consumes one, rotates modulo eight and signals through its backing block") {
    using enum Direction;
    for (auto game : games) for (auto item : {items::item_frame,items::glow_item_frame}) {
        Field field(game);
        constexpr BlockPos wall{56,65,11}, sensor{56,65,12}, dust{56,65,13};
        const PlayerUse mount{player,36,wall,north,south,south,false,true,3,3};
        auto initial = field.step({PlayerPresence{player,feet},PlayerMode{player,0},place({56,63,8},blocks::stone()),
            place(wall,blocks::stone()),place(sensor.relative(down),blocks::stone()),place(dust.relative(down),blocks::stone()),
            place(sensor,blocks::comparator(south)),place(dust,blocks::wire()),SetPlayerSlot{player,36,{item,2}},mount});
        require(initial.overworld().entities.size() == 1 && initial.players.front().slots[36] == ItemStack{item,1},
                "one hanging decoration and one in hand");
        const auto& actor = initial.overworld().entities.front();
        require(actor.hanging() && actor.wall().object.face == north && actor.position == Vec3{56.5,65.5,10.96875},
                "the center is a thirty-second of a block from the wall");
        const auto twice = field.step({mount});
        require(twice.overworld().entities.size() == 1 && twice.players.front().slots[36].count == 1,"overlap rejected");
        const PlayerUseAnimal use{player,actor.id,0,true};
        auto changed = field.step({SetPlayerSlot{player,36,{items::apple,3}},use});
        for (int r = 0; r <= 8; ++r) {
            if (r) changed = field.step({use});
            const auto& d = changed.overworld().entities.front().wall().object;
            require(d.item == ItemStack{items::apple,1} && d.rotation == r%8 && changed.players.front().slots[36].count == 2,
                    "only insertion consumes the held item");
            field.open(changed);
            field.step();
            field.step();
            require(field.strict->block(level,dust).value().level() == 1+r%8, "delayed analog output across a restart");
        }
        const PlayerAttackAnimal strike{player,actor.id,30};
        auto emptied = field.step({SetGameRule{"doEntityDrops",false},use,strike});
        require(emptied.overworld().entities.size() == 1 && emptied.overworld().entities.front().wall().object.item.empty() &&
                emptied.overworld().entities.front().wall().object.rotation == 1,"first strike removes only the display");
        field.step();
        field.step();
        require(field.strict->block(level,dust).value().level() == 0,"empty frame gives no power");
        require(field.step({strike}).overworld().entities.empty(),"second strike takes down the frame");
    }
}

CIRCUIT_TEST("the 101st support check distinguishes fixed, unsupported and multi-cell paintings") {
    using enum Direction;
    for (auto game : games) for (int mode = 0; mode < 3; ++mode) {
        Field field(game);
        const bool art = mode == 2;
        SummonEntity request{art ? "minecraft:painting" : "minecraft:item_frame",{56.,65.,9.},{}};
        auto& d = request.hanging.emplace().object;
        d.cell = {56,65,9};
        d.face = south;
        d.fixed = mode == 1;
        if (art) d.variant = painting_index("skull_and_roses",field.bundle.protocol).value();
        else d.item = {items::apple,1};
        auto state = field.step({place({56,65,8},blocks::stone()),place({57,65,8},blocks::stone()),
                                place({56,66,8},blocks::stone()),place({57,66,8},blocks::stone()),request});
        require(state.overworld().entities.size() == 1 && state.overworld().entities.front().position == d.center(art),
                "explicit summon geometry");
        state.level(level).entities.front().wall().support_ticks = 99;
        field.open(state);
        const auto hundred = field.step({place(art ? BlockPos{57,66,8} : BlockPos{56,65,8},blocks::air())});
        require(hundred.overworld().entities.size() == 1,"no early removal on block change");
        field.open(hundred);
        const auto next = field.step();
        const auto& list = next.overworld().entities;
        if (mode == 1) require(list.size() == 1 && list.front().hanging(),"fixed frame ignores missing wall");
        else {
            require(list.size() == (art ? 1u : 2u) && std::ranges::all_of(list,[](const auto& e) {
                return e.kind == EntityKind::item;
            }),"each display drops once, including its contents");
        }
    }
}

CIRCUIT_TEST("interaction remembers both player actions independently of the response switch") {
    for (auto game : games) for (const bool response : {false,true}) {
        Field f(game);
        SummonEntity zone{"minecraft:interaction",{56.5,64.,10.5},{.1,.2,.3}};
        auto& d = zone.exhibit.emplace().object;
        d.width = 2.25f;
        d.height = 1.75f;
        if (response) d.flags = Exhibit::response;
        auto state = f.step({PlayerPresence{player,feet},PlayerMode{player,0},place({56,63,8},blocks::stone()),zone});
        require(state.overworld().entities.size() == 1,"summon one interaction target");
        const auto id = state.overworld().entities.front().id;
        const auto touched = f.step({SetPlayerSlot{player,36,{items::apple,3}},PlayerUseAnimal{player,id,0,true}});
        const auto& target = touched.overworld().entities.front();
        const auto first = target.exhibit().object.use;
        require(first.player == player && first.timestamp > 0 && target.exhibit().object.attack == ExhibitContact{} &&
                touched.players.front().slots[36] == ItemStack{items::apple,3},"use records no attack or inventory change");
        f.open(touched);
        const auto hit = f.step({PlayerAttackAnimal{player,id,30}});
        const auto& after = hit.overworld().entities.front();
        const auto& data = after.exhibit().object;
        require(after.position == zone.position && after.velocity == zone.velocity && data.use == first &&
                data.attack.player == player && data.attack.timestamp > first.timestamp,
                "motion remains data and the independent attack clock advances after restore");
        f.open(hit);
        require(f.step({RemoveEntity{id}}).overworld().entities.empty(),"command removal without drops");
    }
}

CIRCUIT_TEST("display and marker data are not simulated as falling bodies") {
    for (auto game : games) for (auto type : {ExhibitType::marker,ExhibitType::item,ExhibitType::block,ExhibitType::text}) {
        Field f(game);
        SummonEntity actor{std::string(exhibit_types[std::to_underlying(type)]),feet,{.5,1.,.25}};
        auto& p = actor.exhibit.emplace();
        p.tags = {"unchanged"};
        if (type == ExhibitType::item) p.object.item = {items::apple,4};
        if (type == ExhibitType::block) p.object.state = blocks::stone().raw();
        if (type != ExhibitType::marker) p.object.transform.scale = {1.f,3.f,-2.f};
        const auto start = f.step({actor});
        require(start.overworld().entities.size() == 1,"one display actor");
        f.open(start);
        const auto later = f.step();
        const auto& saved = later.overworld().entities.front();
        require(saved.exhibition() && saved.position == feet && saved.velocity == actor.velocity &&
                saved.exhibit().object == p.object && std::ranges::equal(saved.exhibit().tags.values(),p.tags),"static projection");
    }
}

CIRCUIT_TEST("a creaking wakes inside twelve blocks and looks through a clear cone only") {
    for (auto game : games) {
        Field f(game);
        const Vec3 start{56.5,64.,1.5};
        const auto initial = f.step({PlayerPresence{player,start},PlayerMode{player,0},SetDayTime{18000}});
        const auto tree = [](const WorldDump& state) {
            return std::get<CreakingData>(state.overworld().entities.front().mob().equipped().profile.data);
        };
        for (const auto distance : {11.99,12.}) {
            auto state = initial;
            ground_actor(state,EntityKind::creaking,{56.5,64.,1.5+distance});
            f.open(state);
            auto awake = f.step();
            require(tree(awake).active == (distance < 12.) && tree(awake).frozen == (distance < 12.),
                    "activation uses strict distance");
            if (distance >= 12.) continue;
            for (float yaw : {59.5f,60.f,180.f}) {
                f.open(awake);
                const auto after = f.step({PlayerMove{player,start,yaw,0,true}});
                require(tree(after).active && tree(after).frozen == (yaw < 60.f),"turning past the edge releases movement");
            }
            f.open(awake);
            const auto mask = f.step({SetPlayerSlot{player,5,{items::carved_pumpkin,1}}});
            require(tree(mask).active && !tree(mask).frozen,"a pumpkin releases the gaze of a woken creaking");
            f.open(awake);
            const auto hidden = f.step({place({56,64,6},blocks::stone()),place({56,65,6},blocks::stone()),
                                        place({56,66,6},blocks::stone())});
            require(tree(hidden).active && !tree(hidden).frozen,"a wall prevents observation");
        }
    }
}

CIRCUIT_TEST("a giant is inert and an unbound creaking can die or strike when unobserved") {
    for (auto game : games) {
        Field f(game);
        auto base = f.step({PlayerPresence{player,feet},PlayerMode{player,0},SetDayTime{18000},
                            place({56,63,8},blocks::stone()),place({56,63,9},blocks::stone())});
        auto giant = base;
        ground_actor(giant,EntityKind::giant,{56.5,64.,9.5});
        f.open(giant);
        const auto waiting = f.step();
        const auto& body = waiting.overworld().entities.front();
        require(body.mob().health == 100.f && body.mob().activity.target == PlayerKey{} &&
                waiting.players.front().avatar->living.health == 20.f,"giant does not acquire or hit the player");
        const auto id = ground_actor(base,EntityKind::creaking,{56.5,64.,9.5}).id;
        f.open(base);
        const auto looking = f.step();
        require(looking.players.front().avatar->living.health == 20.f &&
                of_kind(f.strict->events(),TraceKind::creaking_watch).size() == 1,"observed body does not hit");
        const auto turn = PlayerMove{player,feet,180.f,0,true};
        const auto struck = f.step({turn});
        require(struck.players.front().avatar->living.health == 17.f &&
                of_kind(f.strict->events(),TraceKind::creaking_swing).size() == 1,"three points of melee damage");
        f.open(looking);
        require(f.step({turn}) == struck,"restart preserves the activation edge");
        f.open(looking);
        const auto killed = f.step({PlayerAttackAnimal{player,id,30}});
        require(killed.overworld().entities.front().mob().health == 0.f,"one ordinary hit kills an independent creaking");
    }
}

CIRCUIT_TEST("a bound creaking recoils once per eight ticks and tears down after its heart is broken") {
    constexpr BlockPos root{56,65,12};
    for (auto game : games) {
        Field f(game);
        const auto heart = structure_part(f,"creaking_heart");
        const auto log = structure_part(f,"pale_oak_log");
        auto seed = f.step({PlayerPresence{player,feet},PlayerMode{player,0},SetDayTime{18000},
                            place({56,63,8},blocks::stone()),place({56,63,10},blocks::stone()),
                            place(root.relative(Direction::down),log),place(root.relative(Direction::up),log),
                            place(root,heart)});
        const auto* cell = block_entity_at(seed,root);
        require(cell && cell->heart && !cell->heart->linked(),"vacant with natural spawning off");
        auto& actor = ground_actor(seed,EntityKind::creaking,{56.5,64.,10.5});
        std::get<CreakingData>(actor.mob().edit_equipped().profile.data).home = root;
        auto& link = seed.level(level).block_entities.front().second.heart.edit();
        link.high = actor.uuid.high;
        link.low = actor.uuid.low;
        const auto hit = PlayerAttackAnimal{player,actor.id,30};
        f.open(seed);
        auto after = f.step();
        require(block_entity_at(after,root)->heart->power == 14,"distance read by comparator");
        for (int i = 0; i <= 16; ++i) {
            after = f.step({hit});
            const auto& events = f.strict->events();
            const auto& m = after.overworld().entities.front().mob();
            const auto recoils = of_kind(events,TraceKind::creaking_recoil);
            // Every blow is answered. All but one in eight are refused.
            require(m.health == 1 && !m.hurt_time && recoils.size() == 1 && (recoils.front().c == 1) == (i % 8 != 0),
                    "impact cooldown is separate from ordinary hurt time");
            const auto deposits = of_kind(events,TraceKind::resin_grow).size();
            require(i == 0 ? (deposits == 2 || deposits == 3) : !deposits,
                    "one resin batch during the longer heart cooldown even with mob griefing disabled");
            if (i == 4 || i == 9) f.open(after);
        }
        const auto breaking = f.step({PlayerBreak{player,root,true}});
        require(!block_entity_at(breaking,root) && of_kind(f.strict->events(),TraceKind::creaking_crumble).size() == 1,
                "breaking the heart starts the long teardown");
        require(!breaking.overworld().entities.front().mob().health,"bound guardian enters its death pose");
        f.open(breaking);
        for (unsigned i = 0; i < 43; ++i) after = f.step();
        require(after.overworld().entities.front().kind == EntityKind::creaking,"guardian survives the normal death timeout");
        after = f.step();
        require(std::ranges::none_of(after.overworld().entities,[](const auto& e){return e.kind == EntityKind::creaking;}),
                "the guardian disintegrates on the forty-fifth step");
    }
}

CIRCUIT_TEST("a temporarily missing guardian reserves the heart while its column returns") {
    constexpr BlockPos root{56,65,10};
    for (auto game : games) {
        Field f(game);
        const auto log = structure_part(f,"pale_oak_log");
        SetBlock put{root,structure_part(f,"creaking_heart").raw(),{},true};
        put.heart.edit() = Heart{15,45};
        auto seed = f.step({SetDayTime{18000},place(root.relative(Direction::down),log),
                            place(root.relative(Direction::up),log),put});
        for (int i = 0; i < 19; ++i) seed = f.step();
        require(block_entity_at(seed,root)->heart->linked(),"UUID remains reserved at twenty ticks");
        f.open(seed);
        for (int i = 0; i < 20; ++i) seed = f.step();
        require(!block_entity_at(seed,root)->heart->linked(),"a genuinely missing actor eventually releases the binding");
    }
}

CIRCUIT_TEST("a creaking steps onto carpet over a full block only with clearance") {
    for (auto game : games) for (int mode : {0,1,2}) {
        Field f(game);
        std::vector<CommandBody> edit{place({56,63,8},blocks::stone()),place({57,63,8},blocks::stone()),
                                      place({57,64,8},blocks::stone()),
                                      place({57,65,8},structure_part(f,"white_carpet"))};
        if (mode == 1) edit.push_back(place({56,67,8},blocks::stone()));
        auto state = f.step(std::move(edit));
        auto& actor = ground_actor(state,mode == 2 ? EntityKind::giant : EntityKind::creaking,
                                   {mode == 2 ? 55.15 : 56.5,64.,8.5});
        actor.on_ground = true;
        actor.velocity = {.24,-.08,0};
        f.open(state);
        const auto after = f.step();
        const auto& body = after.overworld().entities.front();
        require(body.position.y == (mode ? 64. : 65.0625),"ceiling and species limit constrain the rise");
        if (!mode) require(body.position.x > 56.6 && body.on_ground,"step makes horizontal progress on the carpet");
    }
}

CIRCUIT_TEST("an eye with no target leaves the hand unchanged and a summoned eye has versioned guidance") {
    for (auto game : games) {
        Field f(game);
        auto state = f.step({PlayerPresence{player,feet},PlayerMode{player,0},place({56,63,8},blocks::stone()),
                             SetPlayerSlot{player,36,{items::ender_eye,2}}});
        const PlayerUseItem use{player,36,feet,0,0,4.5,true,{},true};
        const auto quiet = f.step({use});
        require(quiet.players.front().slots[36] == state.players.front().slots[36] &&
                quiet.overworld().entities.empty(),"empty structure set");
        SummonEntity eye{"minecraft:eye_of_ender",{56.5,66.,8.5},{.5,.1,-.5}};
        eye.eye.emplace().item = {items::apple,7};
        state = f.step({eye});
        require(state.overworld().entities.size() == 1,"one eye");
        const auto before = state.overworld().entities.front();
        require(before.eye().item == ItemStack{items::apple,1} && !before.eye().guided,"one displayed apple");
        f.open(state);
        auto moved = f.step();
        auto& actor = moved.level(DimensionId::overworld).entities.front();
        require(actor.tick_count == before.tick_count+1 && actor.position.x == before.position.x+before.velocity.x,
                "motion precedes steering");
        require((actor.velocity == eye.velocity) == (f.bundle.protocol == 772),"summon has no steering on 772");
        actor.tick_count = 80;
        for (auto drop : {false,true}) {
            actor.eye().guided = true;
            actor.eye().aim = {58.,67.,7.};
            actor.eye().survives = drop;
            f.open(moved);
            const auto ended = f.step();
            const auto& items_left = ended.overworld().entities;
            require(items_left.size() == std::size_t(drop),"expiry on turn 81");
            if (drop) require(items_left.front().kind == EntityKind::item &&
                items_left.front().saved_stack() == ItemStack{items::apple,1},"saved return choice and item");
        }
    }
}

CIRCUIT_TEST("a resting bat keeps its ceiling, and a nearby player wakes it once") {
    for (auto game : games) {
        Field f(game);
        auto s = f.step({place({56,65,8}, blocks::stone())});
        auto& actor = ground_actor(s, EntityKind::bat);
        wildlife::as<wildlife::Bat>(actor.mob().edit_equipped().profile).hanging = true;
        f.open(s);
        auto a = f.step();
        const auto& bat = a.overworld().entities.front();
        require(wildlife::as<wildlife::Bat>(bat.mob().equipped().profile).hanging &&
                bat.position.y > 64.09 && bat.velocity == Vec3{}, "ceiling rest");
        a = f.step({PlayerPresence{player, {58.5,64.,8.5}}, PlayerMode{player,0}});
        require(!wildlife::as<wildlife::Bat>(a.overworld().entities.front().mob().equipped().profile).hanging &&
                of_kind(f.strict->events(), TraceKind::bat_takeoff).size() == 1, "alert takes flight");
        const auto next = f.step();
        f.open(a);
        require(f.step() == next, "flight target and random state survive a restart");
    }
}

CIRCUIT_TEST("a bee can sting only once, with poison on normal and hard") {
    for (auto game : games) for (std::uint8_t mode : {1,2,3}) {
        Field f(game);
        auto s = f.step({PlayerPresence{player, feet}, PlayerMode{player,0},
                         place({56,63,8},blocks::stone()), SetDifficulty{mode}});
        auto& actor = ground_actor(s, EntityKind::bee, {56.5,64.8,9.3});
        auto& bee = wildlife::as<wildlife::Bee>(actor.mob().edit_equipped().profile);
        bee.angry_at = player;
        bee.anger = 492;
        f.open(s);
        const auto a = f.step();
        const auto& hurt = a.players.front().avatar->living;
        const auto& stung = wildlife::as<wildlife::Bee>(a.overworld().entities.front().mob().equipped().profile);
        require(hurt.health == (mode == 3 ? 17.f : 18.f) && stung.stung && !stung.anger, "sting and calm");
        require(bool(living::amplifier(hurt, 18)) == (mode != 1), "poison is difficulty dependent");
        require(of_kind(f.strict->events(), TraceKind::bee_attack).size() == 1, "one attacker");
        f.open(a);
        (void)f.step();
        require(of_kind(f.strict->events(), TraceKind::bee_attack).empty(), "no second sting");
    }
}

CIRCUIT_TEST("wolf armor absorbs the protected difference including breakage but not tagged damage") {
    using namespace circuit::gameplay::detail;
    using namespace circuit::contracts::animal_arrow_event;
    Entity dog{EntityKind::wolf};
    auto& body = dog.mob();
    auto& p = body.edit_equipped().profile;
    auto& shell = p.at(GearSlot::body);
    auto& pet = wildlife::as<wildlife::Wolf>(p);
    pet.owner = player;
    pet.sitting = true;
    p.drop[6] = 2.f;
    shell = {items::wolf_armor,1};
    require(wound_hostile_mob(dog, 1.25f, false) && body.health == 8.f &&
            !pet.sitting && body.hurt_time == 10 && shell.damage == 2, "round up and stand");
    require(wound_hostile_mob(dog, 2.f, false) && shell.damage == 3 && body.health == 8.f, "round the excess");
    require(!wound_hostile_mob(dog, 1.f, false) && shell.damage == 3, "weaker follow-up");
    shell.damage = 62;
    require(wound_hostile_mob(dog, 18.f, false) && shell.empty() && !p.drop[6] && body.health == 8.f,
            "break without leaking damage");
    for (auto what : {Environment::drown, Environment::in_fire}) {
        Entity animal{EntityKind::wolf};
        auto& armor = animal.mob().edit_equipped().profile.at(GearSlot::body);
        armor = {items::wolf_armor, 1};
        const auto defense = contact_defense(nullptr, animal, TraceKind::animal_environment_hurt, environment_flags(what));
        require(wound_hostile_mob(animal, 2.f, false, false, false, false, false, defense) &&
                armor.damage == (what == Environment::drown ? 0 : 2) &&
                animal.mob().health == (what == Environment::drown ? 6.f : 8.f), "independent bypass tags");
    }
}

CIRCUIT_TEST("two shoulder parrots survive a restart and return with the original UUIDs") {
    for (const auto game : games) {
        Field f(game);
        auto s = f.step({PlayerPresence{player, feet}, PlayerMode{player, 0}, place({56,63,8}, blocks::stone())});
        std::array<circuit::entity::Uuid, 2> originals{};
        for (unsigned i = 0; i < 2; ++i) {
            auto& e = ground_actor(s, EntityKind::parrot);
            originals[i] = e.uuid;
            auto& bird = wildlife::as<wildlife::Parrot>(e.mob().edit_equipped().profile);
            bird.variant = static_cast<std::uint8_t>(i + 2);
            bird.owner = player;
            bird.perch_delay = 0;
        }
        f.open(s);
        auto pair = f.step();
        const auto& inv = pair.players.front();
        require(pair.overworld().entities.empty() && inv.valid_shoulders() && inv.shoulder_mask == 3 &&
                inv.on_shoulder(false)->uuid == originals.front() && inv.on_shoulder(true)->uuid == originals.back(),
                "private records, no extra world entities");
        pair.players.front().shoulder_delay = 0;
        pair.players.front().shoulder_release = true;
        f.open(pair);
        const auto left = f.step();
        require(!left.players.front().shoulder_mask && left.overworld().entities.size() == 2, "both sides clear");
        for (unsigned i = 0; i < 2; ++i) {
            const auto& e = left.overworld().entities.at(i);
            const auto& bird = wildlife::as<wildlife::Parrot>(e.mob().equipped().profile);
            require(e.uuid == originals[i] && e.id.value >= pair.next_entity_id && bird.owner == player &&
                    bird.variant == i + 2 && bird.perch_delay, "fresh runtime ID and stable bird");
        }
        f.open(left);
    }
}

CIRCUIT_TEST("guardian rays retain aquatic prey identity over restart and apply the protected excess") {
    for (auto game : games) for (auto kind : {EntityKind::guardian, EntityKind::elder_guardian}) {
        Field field(game);
        auto state = field.step();
        const auto prey = ground_actor(state, EntityKind::glow_squid, {56.5,64.,2.5}).uuid;
        state.level(level).entities.front().mob().no_ai = true;
        auto& source = ground_actor(state, kind);
        auto& aim = source.mob().edit_equipped().aim.edit();
        aim.target[0] = {{prey.high, prey.low}, false};
        aim.delay[0] = 1;
        field.open(state);
        const auto after = field.step();
        const auto& animal = after.overworld().entities.front();
        require(animal.mob().health == (kind == EntityKind::guardian ? 4.f : 2.f), "two linked ray pulses");
        require(wildlife::as<wildlife::GlowSquid>(animal.mob().equipped().profile).dark_ticks == 100, "ink blackout");
        require(!after.overworld().entities[1].mob().equipped().aim.read().target[0], "beam retired");
        field.open(after);
    }
}

CIRCUIT_TEST("an axolotl's remaining hunting delay prevents another tadpole attack") {
    for (auto game : games) for (bool cooling : {true, false}) {
        Field field(game);
        auto state = field.step({place({56, 64, 8}, blocks::water_source()),
                                 place({56, 64, 9}, blocks::water_source())});
        const auto target = ground_actor(state, EntityKind::tadpole, {56.5,64.,9.5}).uuid;
        state.level(level).entities.front().mob().no_ai = true;
        auto& hunter = ground_actor(state, EntityKind::axolotl);
        hunter.mob().victim = target;
        auto& profile = hunter.mob().edit_equipped().profile;
        if (cooling) wildlife::as<wildlife::Axolotl>(profile).hunting = 399;
        field.open(state);
        const auto current = field.step();
        const auto& bodies = current.overworld().entities;
        require(bodies.front().mob().health == (cooling ? 6.f : 4.f), "prey contact");
        require(of_kind(field.strict->events(), TraceKind::axolotl_attack).size() == (cooling ? 0u : 1u),
                "one bite sound on contact");
        field.open(current);
    }
}

CIRCUIT_TEST("frogspawn and sniffer eggs retain scheduled incubation independently of random ticks") {
    for (auto game : games) for (auto substrate : {0, 1, 2}) {
        Field field(game);
        const bool frog = !substrate;
        const BlockPos pos{56, 64, 8};
        const auto below = pos.relative(Direction::down);
        const auto clutch = frog ? registry_block("frogspawn") : registry_block("sniffer_egg", {{"hatch", "2"}});
        auto state = field.step({place(below.relative(Direction::down), blocks::stone()),
            place(below.relative(Direction::west), blocks::stone()), place(below.relative(Direction::south), blocks::stone()),
            place(below.relative(Direction::east), blocks::stone()), place(below.relative(Direction::north), blocks::stone()),
            place(below, frog ? blocks::water_source() : substrate == 1 ? registry_block("moss_block") : blocks::stone()),
            place(pos, clutch)});
        auto& queue = state.level(level).ticks;
        auto job = std::ranges::find_if(queue, [&](const auto& q) {
            return q.list == TickList::block && q.tick.pos == pos && q.tick.registry_target == registry_tick_target(clutch);
        });
        require(job != queue.end(), "delay recorded at placement");
        const auto delay = job->tick.due - state.time;
        const auto base = substrate == 1 ? 4000u : 8000u;
        require(frog ? (delay >= 3600 && delay < 12000) : (delay >= base && delay < base + 300),
                "surface-specific interval");
        job->tick.due = state.time + 1;
        field.open(state);
        const auto result = field.step();
        require(field.strict->block(level, pos).value().is_air(), "shell gone");
        const auto& all = result.overworld().entities;
        const auto count = std::ranges::count(all, frog ? EntityKind::tadpole : EntityKind::sniffer, &Entity::kind);
        require(frog ? count >= 2 && count <= 5 : count == 1, "one clutch");
        for (const auto& body : all) {
            if (body.kind == EntityKind::sniffer) require(body.mob().equipped().profile.age == -47999, "long growth");
            if (body.kind == EntityKind::tadpole)
                require(body.mob().persistent && body.mob().equipped().profile.age == 1, "fresh hatchling");
        }
    }
}

CIRCUIT_TEST("aquatic air clocks separate skin moisture from breathing and movement goals") {
    for (auto game : games) for (const auto kind : {EntityKind::squid, EntityKind::glow_squid, EntityKind::axolotl,
                                                   EntityKind::frog, EntityKind::tadpole, EntityKind::turtle, EntityKind::dolphin}) {
        Field field(game);
        auto state = field.step({place({56,63,8}, blocks::stone())});
        auto& body = ground_actor(state, kind);
        body.mob().no_ai = true;
        body.air = 2;
        field.open(state);
        const auto first = field.step();
        const bool aquatic = kind == EntityKind::squid || kind == EntityKind::glow_squid || kind == EntityKind::tadpole;
        require(first.overworld().entities.front().air == (aquatic ? 1 : kind == EntityKind::dolphin ? 4800 : 6),
                "NoAI opening breath");
        if (!aquatic) continue;
        auto late = first;
        auto& dying = late.level(level).entities.front();
        dying.air = -19;
        const auto hp = dying.mob().health;
        field.open(late);
        const auto pulse = field.step();
        require(pulse.overworld().entities.front().mob().health == hp - 2 && pulse.overworld().entities.front().air == 0,
                "damage on reaching minus twenty");
        if (kind != EntityKind::tadpole) continue;
        dying.mob().edit_equipped().profile.age = 23999;
        dying.air = 100;
        field.open(late);
        const auto grown = field.step();
        const auto& adult = grown.overworld().entities.front();
        require(adult.kind == EntityKind::frog && adult.id != dying.id && adult.mob().health == 10.f &&
                adult.mob().no_ai && adult.mob().persistent, "metamorphosis retains NoAI and starts with full health");
    }
}

CIRCUIT_TEST("wild animal care exchanges containers, consumes stew effects once and strips five mushrooms") {
    for (auto game : games) {
        Field field(game);
        auto state = field.step({PlayerPresence{player, feet}, PlayerMode{player, 0}, place({56, 63, 8}, blocks::stone()),
                                 place({56, 63, 10}, blocks::stone()), SetGameRule{"doMobLoot", false}});
        auto& animal = ground_actor(state, EntityKind::mooshroom, {56.5, 64., 10.5});
        animal.mob().no_ai = true;
        animal.mob().health = 7.5f;
        auto& p = animal.mob().edit_equipped().profile;
        p.age = 33;
        wildlife::as<wildlife::Mooshroom>(p).brown = true;
        const PlayerUseAnimal use{player, animal.id, 0, true};
        field.open(state);
        auto served = field.step({SetPlayerSlot{player, 36, {items::bucket, 1}}, use});
        require(served.players.front().slots[36] == ItemStack{items::milk_bucket, 1}, "milk");
        auto fed = field.step({SetPlayerSlot{player, 36, {items::oxeye_daisy, 1}}, use});
        const auto& dose = wildlife::as<wildlife::Mooshroom>(fed.overworld().entities.front().mob().equipped().profile);
        require(fed.players.front().slots[36].empty() && dose.effect && dose.duration == 140, "flower stored");
        field.open(fed);
        const auto first = field.step({SetPlayerSlot{player, 36, {items::bowl, 1}}, use});
        const auto& stew = first.players.front().slots[36];
        require(stew.item == items::suspicious_stew && !stew.components.empty() &&
                stew.components.protocol() == field.bundle.protocol, "versioned stew effects");
        const auto second = field.step({SetPlayerSlot{player, 36, {items::bowl, 1}}, use});
        require(second.players.front().slots[36] == ItemStack{items::mushroom_stew, 1}, "dose consumed");
        const auto shorn = field.step({SetPlayerSlot{player, 36, {items::shears, 1}}, use});
        require(shorn.players.front().slots[36].damage == 1 &&
                of_kind(field.strict->events(), TraceKind::mooshroom_shear).size() == 1, "one shearing");
        const auto& all = shorn.overworld().entities;
        const auto cow = std::ranges::find(all, EntityKind::cow, &Entity::kind);
        require(cow != all.end() && cow->animal_health() == 10.f && cow->animal().timers.age > 0 &&
                cow->animal().timers.no_ai && cow->animal_traits().persistent, "converted animal");
        require(std::ranges::count(all, EntityKind::item, &Entity::kind) == 5, "five drops even without death loot");
    }
}

CIRCUIT_TEST("armadillo brushing and owned wolf body armor share the scute item") {
    for (auto game : games) for (const auto wolf : {true, false}) {
        Field field(game);
        auto state = field.step({PlayerPresence{player, feet}, PlayerMode{player, 0},
                                 place({56, 63, 8}, blocks::stone()), place({56, 63, 10}, blocks::stone())});
        auto& animal = ground_actor(state, wolf ? EntityKind::wolf : EntityKind::armadillo, {56.5, 64., 10.5});
        animal.mob().no_ai = true;
        const PlayerUseAnimal use{player, animal.id, 0, true};
        auto& p = animal.mob().edit_equipped().profile;
        if (!wolf) {
            wildlife::as<wildlife::Armadillo>(p).state = 2;
            field.open(state);
            const auto brushed = field.step({SetPlayerSlot{player, 36, {items::brush, 1}}, use});
            require(brushed.players.front().slots[36].damage == 16 &&
                    of_kind(field.strict->events(), TraceKind::armadillo_brush).size() == 1, "scared armadillo");
            continue;
        }
        auto& dog = wildlife::as<wildlife::Wolf>(p);
        dog.owner = player;
        dog.sitting = true;
        field.open(state);
        const auto worn = field.step({SetPlayerSlot{player, 36, {items::wolf_armor, 1, 43}}, use});
        require(worn.overworld().entities.front().mob().equipped().profile.drop[6] == 2.f, "guaranteed return");
        field.open(worn);
        const auto fixed = field.step({SetPlayerSlot{player, 36, {items::armadillo_scute, 1}}, use});
        require(fixed.overworld().entities.front().mob().equipped().profile.gear[6].damage == 35 &&
                fixed.players.front().slots[36].empty(), "sitting wolf repair");
        const auto sheared = field.step({SetPlayerSlot{player, 36, {items::shears, 1}}, use});
        require(sheared.overworld().entities.front().mob().equipped().profile.gear[6].empty() &&
                sheared.players.front().slots[36].damage == 1, "shears remove the armor");
    }
}

CIRCUIT_TEST("snow trails ignore natural accumulation, shear once, and obey mob griefing") {
    for (auto game : games) for (const bool enabled : {true, false}) {
        Field field(game);
        auto state = field.step({PlayerPresence{player, feet}, PlayerMode{player, 0},
                             SetGameRule{"mobGriefing", enabled}, SetGameRule{"snowAccumulationHeight", 0},
                             place({56, 63, 8}, blocks::stone()), place({55, 63, 10}, blocks::stone()),
                             place({55, 63, 11}, blocks::stone()), place({56, 63, 10}, blocks::stone()),
                             place({56, 63, 11}, blocks::stone())});
        auto& golem = ground_actor(state, EntityKind::snow_golem, {56., 64., 11.});
        golem.mob().no_ai = true;
        const PlayerUseAnimal use{player, golem.id, 0, true};
        field.open(state);
        const auto first = field.step({SetPlayerSlot{player, 36, {items::shears, 1}}, use});
        for (int x : {55, 56}) for (int z : {10, 11}) {
            const auto s = field.strict->block(level, {x, 64, z});
            require(enabled ? s == structure_part(field, "snow") : (s && s->is_air()), "four quarter-block samples");
        }
        const auto& actors = first.overworld().entities;
        require(!std::get<SnowGolemData>(actors.front().mob().equipped().profile.data).pumpkin &&
                first.players.front().slots[36].damage == 1 && actors.size() == 2 &&
                actors.back().kind == EntityKind::item && actors.back().item().stack == ItemStack{items::carved_pumpkin, 1} &&
                of_kind(field.strict->events(), TraceKind::snow_golem_sheared).size() == 1, "carved pumpkin with mob loot disabled");
        field.open(first);
        const auto second = field.step({use});
        require(second.players.front().slots[36].damage == 1 &&
                of_kind(field.strict->events(), TraceKind::snow_golem_sheared).empty(), "no duplicate pumpkin");
    }
}

CIRCUIT_TEST("snow golems fire live owned snowballs at monsters and bypass their own launch box") {
    for (auto game : games) {
        Field field(game);
        auto state = field.step();
        const auto owner = ground_actor(state, EntityKind::snow_golem).uuid;
        auto& target = ground_actor(state, EntityKind::blaze, {56.5, 64., 4.5});
        target.mob().no_ai = true;
        auto& aim = state.level(level).entities.front().mob().edit_equipped().aim.edit();
        aim.target[0] = {{target.uuid.high, target.uuid.low}, false};
        aim.delay[0] = 1;
        field.open(state);
        auto released = field.step();
        auto& actors = released.level(level).entities;
        require(actors.size() == 3 && actors.back().kind == EntityKind::snowball &&
                actors.back().snowball().caster == owner && actors.back().velocity.z < 0. &&
                of_kind(field.strict->events(), TraceKind::snow_golem_shoot).size() == 1, "one mob shot");
        actors.back().velocity = {0., 0., -1.6};
        field.open(released);
        bool struck{};
        for (int i = 0; i < 4 && !struck; ++i) {
            const auto next = field.step();
            if (next.overworld().entities.size() == 3) continue;
            require(next.overworld().entities.at(1).mob().health == 17.f &&
                    of_kind(field.strict->events(), TraceKind::snowball_mob_source).size() == 1,
                    "the blaze loses three health and the source is the snow golem");
            struck = true;
        }
        require(struck, "the shot reaches its target");
    }
}

CIRCUIT_TEST("iron golem repair uses one ingot in survival and never heals beyond 100") {
    for (auto game : games) {
        Field field(game);
        const auto base = field.step({PlayerPresence{player, feet}, place({56, 63, 8}, blocks::stone())});
        for (const bool creative : {false, true}) for (const bool quiet : {false, true}) {
            auto state = base;
            auto& golem = ground_actor(state, EntityKind::iron_golem, {56.5, 64., 10.5});
            golem.mob().no_ai = true;
            golem.mob().health = 74.f;
            golem.mob().silent = quiet;
            const std::uint8_t hand = quiet ? 1 : 0, slot = quiet ? 45 : 36;
            field.open(state);
            const auto use = PlayerUseAnimal{player, golem.id, hand, true};
            const auto first = field.step({PlayerMode{player, static_cast<std::uint8_t>(creative)},
                                          SetPlayerSlot{player, slot, {items::iron_ingot, 3}}, use});
            require(first.overworld().entities.front().mob().health == 99 &&
                    first.players.front().slots[slot].count == (creative ? 3 : 2) &&
                    of_kind(field.strict->events(), TraceKind::iron_golem_repair).size() == (quiet ? 0u : 1u),
                    "the sound and debit are independent");
            field.open(first);
            const auto second = field.step({use});
            require(second.overworld().entities.front().mob().health == 100 &&
                    second.players.front().slots[slot].count == (creative ? 3 : 1), "last point of repair");
            const auto full = field.step({use});
            require(full.players.front().slots[slot] == second.players.front().slots[slot] &&
                    of_kind(field.strict->events(), TraceKind::iron_golem_repair).empty(), "full health refuses an ingot");
        }
    }
}

CIRCUIT_TEST("piglin pickup reserves an item identity only for a displaced offhand") {
    for (auto game : games) for (bool occupied : {false, true}) for (bool space : {false, true}) {
        Field field(game);
        auto state = field.step({SetGameRule{"mobGriefing", 1}});
        const ItemStack sword{items::golden_sword, 1}, gold{items::gold_ingot, 1};
        auto& p = ground_actor(state, EntityKind::piglin).mob().edit_equipped().profile;
        p.pickup = true;
        if (occupied) p.gear[1] = sword;
        auto& pile = Field::add(state);
        pile.set_kind(EntityKind::item);
        pile.item().stack = {items::gold_ingot, 2};
        if (!space) state.next_entity_id = UINT64_MAX;
        field.open(state);
        const auto after = field.step();
        const auto& actors = after.overworld().entities;
        const auto& gear = actors.front().mob().equipped();
        const bool taken = !occupied || space;
        require(gear.admire == (taken ? 120 : 0) && gear.profile.gear[1] == (taken ? gold : sword) &&
                actors.at(1).item().stack.count == (taken ? 1 : 2), "one ingot moves or both stacks stay put");
        require(of_kind(field.strict->events(), TraceKind::mob_collect).size() == unsigned(taken),
                "only a committed pickup has a receipt");
        if (occupied && space)
            require(actors.size() == 3 && actors.back().item().stack == sword &&
                    actors.back().item_thrower() == actors.front().uuid, "the previous item falls once");
        else require(actors.size() == 2, "no new item");
        field.open(after);
    }
}

CIRCUIT_TEST("ground mob deaths need birth capacity only when loot or player credit creates a drop") {
    for (auto game : games) for (bool credit : {false, true}) for (bool space : {false, true}) {
        Field field(game);
        auto state = field.step({SetGameRule{"doMobLoot", 1}});
        ground_actor(state, EntityKind::iron_golem).mob().player_created = true;
        auto& bug = ground_actor(state, EntityKind::silverfish, {57.75, 64., 8.5});
        bug.mob().no_ai = true;
        bug.mob().health = 2.f;
        bug.mob().player_credit = credit ? 40 : 0;
        state.level(level).entities.front().mob().victim = bug.uuid;
        if (!space) state.next_entity_id = UINT64_MAX;
        const auto before = state.next_entity_id;
        field.open(state);
        const auto after = field.step();
        const auto& actors = after.overworld().entities;
        const auto target = std::ranges::find(actors, bug.id, &Entity::id);
        const bool killed = !credit || space;
        require(target != actors.end() && target->mob().health == (killed ? 0.f : 2.f) &&
                target->mob().hurt_time == (killed ? 9 : 0), "only a required birth can refuse the wound");
        // Five points leave as orbs of three, one and one.
        const unsigned orbs = credit && space ? 3 : 0;
        require(after.next_entity_id == before + orbs &&
                actors.size() == 2u + orbs, "exact experience count without a phantom identity");
        require(of_kind(field.strict->events(), TraceKind::mob_melee_source).size() == static_cast<unsigned>(killed),
                "no partial receipt on a refused kill");
    }
}

CIRCUIT_TEST("iron golem and silverfish melee sources remain distinct from projectile owners") {
    for (auto game : games) {
        Field field(game);
        auto state = field.step();
        ground_actor(state, EntityKind::iron_golem).mob().player_created = true;
        auto& target = ground_actor(state, EntityKind::silverfish, {57.75, 64., 8.5});
        target.mob().health = 2.f;
        target.mob().no_ai = true;
        auto& guard = state.level(level).entities.front();
        guard.mob().victim = target.uuid;
        field.open(state);
        const auto after = field.step();
        const auto events = field.strict->events();
        const auto source = std::ranges::find(events, TraceKind::mob_melee_source, &TraceRecord::kind);
        require(source != events.end() && source != events.begin() && events.end() - source >= 2 &&
                source->a == guard.id.value && source->b == target.id.value &&
                mob_melee_group(source[-1], *source, source[1]) &&
                source[1].kind == TraceKind::silverfish_projectile_hurt &&
                !after.overworld().entities.at(1).mob().health, "living source and fatal contact");
        require(of_kind(events, TraceKind::iron_golem_attack).size() == 1 &&
                of_kind(events, TraceKind::player_arrow_source).empty(), "attack has no player reward owner");
        field.open(after);
        const auto later = field.step();
        require(later.overworld().entities.front().mob().victim == circuit::entity::Uuid{} &&
                of_kind(field.strict->events(), TraceKind::mob_melee_source).empty(), "a corpse cannot be followed");
    }
}

CIRCUIT_TEST("ground mob melee range includes the widths of both actors") {
    for (auto game : games) for (const bool guard : {false, true}) {
        Field field(game);
        const auto start = field.step({PlayerPresence{player, feet}, PlayerMode{player, 0},
                                       place({56, 63, 8}, blocks::stone())});
        for (const double reach : {1.3282, 1.3284}) {
            auto state = start;
            const auto kind = guard ? EntityKind::iron_golem : EntityKind::silverfish;
            auto& source = ground_actor(state, kind, {feet.x, feet.y, feet.z + reach + (guard ? .5 : 0.)});
            auto& m = source.mob();
            m.activity.target = player;
            if (guard) {
                m.angry_at = player;
                m.anger_time = 430;
            }
            field.open(state);
            const auto after = field.step();
            const auto event = guard ? TraceKind::iron_golem_attack : TraceKind::silverfish_attack;
            const bool contact = reach == 1.3282;
            const float hp = after.players.front().avatar->living.health;
            require(of_kind(field.strict->events(), event).size() == static_cast<unsigned>(contact) &&
                    (!contact ? hp == 20 : guard ? hp <= 12.5f : hp == 19), "nearest horizontal faces");
            if (contact) {
                field.open(after);
                const auto second = field.step();
                require(second.overworld().entities.front().mob().activity.attack_delay == 19 &&
                        of_kind(field.strict->events(), event).empty(), "the attack delay survives a warm restart");
            }
        }
    }
}

Entity& add_spider(WorldDump& state, EntityKind kind, Vec3 at = feet) {
    auto& e = state.level(level).entities.emplace_back(kind);
    e.position = at;
    e.assign_spawn_id({state.next_entity_id++});
    e.uuid = {13, e.id.value};
    e.seeded = true;
    e.own_random = LevelRandom(1773).state();
    e.spider().persistent = true;
    return e;
}

CIRCUIT_TEST("a resident potion keeps the final zero frame and applies once after hot recovery") {
    for (auto game : games) {
        Field field(game);
        auto start = field.step();
        auto& actor = ground_actor(start, EntityKind::witch);
        actor.mob().health = 3.f;
        auto& potion = actor.mob().edit_witch();
        potion.drink = WitchDrink::healing;
        potion.remaining = 1;
        field.open(start);
        const auto before = field.step();
        const auto& holding = before.overworld().entities.front().mob();
        require(holding.witch().drinking() && !holding.witch().remaining && holding.health == 3.f,
                "last visible frame");
        const auto after = field.step();
        const auto& empty = after.overworld().entities.front().mob();
        require(!empty.witch().drinking() && empty.health == 7.f, "the potion heals four points");
        field.open(before);
        require(field.step() == after, "no extra drink or repeated healing");
    }
}

CIRCUIT_TEST("a second player can feed a cat without receiving the owner's healing or collar privileges") {
    for (auto game : games) {
        Field field(game);
        const auto base = field.step({PlayerPresence{player, feet}, place({56, 63, 8}, blocks::stone())});
        for (const bool owner : {false, true}) for (const bool creative : {false, true}) {
            auto state = base;
            auto& actor = ground_actor(state, EntityKind::cat, {56.5, 64., 10.5});
            actor.mob().no_ai = true;
            actor.mob().health = 2.f;
            actor.mob().edit_cat().profile.owner = owner ? player : PlayerKey{18, 20};
            const auto use = PlayerUseAnimal{player, actor.id, 0, true};
            field.open(state);
            const auto result = field.step({PlayerMode{player, static_cast<std::uint8_t>(creative)},
                                             SetPlayerSlot{player, 36, {items::salmon, 2}}, use});
            const auto& cat = result.overworld().entities.front().mob();
            require(cat.health == (owner ? 4.f : 2.f) && bool(cat.cat().profile.in_love) == !owner &&
                    result.players.front().slots[36].count == (creative ? 2 : 1), "same food, different action");
            require(of_kind(field.strict->events(), TraceKind::cat_status).size() == (owner ? 0u : 1u),
                    "hearts only for breeding");
            const auto dye = field.step({SetPlayerSlot{player, 36, {items::lime_dye, 2}}, use});
            require(dye.overworld().entities.front().mob().cat().profile.collar == (owner ? 5 : 14) &&
                    dye.players.front().slots[36].count == (!owner || creative ? 2 : 1), "owner-only collar");
        }
    }
}

CIRCUIT_TEST("two owned cats can produce only one kitten on the final approach tick") {
    for (auto game : games) {
        Field field(game);
        auto start = field.step();
        for (unsigned i = 0; i < 2; ++i) {
            auto& cat = ground_actor(start, EntityKind::cat, {56.5 + i, 64., 8.5}).mob().edit_cat();
            cat.profile.owner = player;
            cat.profile.collar = i ? 11 : 5;
            cat.profile.variant = i ? CatVariant::calico : CatVariant::all_black;
            cat.profile.in_love = 544;
            cat.courtship = 57;
            cat.mate = {21, 2 - i};
        }
        field.open(start);
        const auto result = field.step();
        const auto& actors = result.overworld().entities;
        require(actors.size() == 3 && actors[0].mob().cat().profile.age > 0 &&
                actors[1].mob().cat().profile.age > 0, "one child and two parents on cooldown");
        const auto& kitten = actors.back().mob().cat().profile;
        require(kitten.owner == player && kitten.age < 0 && (kitten.collar == 5 || kitten.collar == 11) &&
                (kitten.variant == CatVariant::calico || kitten.variant == CatVariant::all_black),
                "inherit from the two parents");
        field.open(start);
        require(field.step() == result, "courtship is bound to the saved partner UUID");
    }
}

CIRCUIT_TEST("a charged breeze resumes the final preparation turn exactly once") {
    for (auto game : games) {
        Field field(game);
        auto state = field.step({PlayerPresence{player, feet}, PlayerMode{player, 0}});
        auto& e = Field::add(state, {56.5, 64., 13.5});
        e.set_kind(EntityKind::breeze);
        auto& m = e.mob();
        m.persistent = m.no_gravity = true;
        m.activity.target = player;
        auto& b = m.edit_breeze();
        b.charging = 2;
        b.shoot = 84;
        field.open(state);
        auto prepared = field.step();
        const auto& actor = prepared.overworld().entities.front();
        require(actor.mob().breeze().charging == 1, "ttl zero");
        const auto fired = field.step();
        const auto events = field.strict->events();
        const auto& bodies = fired.overworld().entities;
        require(bodies.size() == 2 && bodies.front().mob().breeze().recovering == 5 &&
                bodies.back().kind == EntityKind::breeze_wind_charge && bodies.back().fireball().owner == actor.uuid &&
                bodies.back().velocity.z < 0. && bodies.back().fireball().acceleration == 0.,
                "aimed shot followed by recovery");
        require(of_kind(events, TraceKind::breeze_shoot).size() == 1, "one cue per actor");
        field.open(prepared);
        require(field.step() == fired && field.strict->events() == events, "restart repeats the same random draws");
        for (int turn = 0; turn < 5; ++turn) state = field.step();
        const auto& after = state.overworld().entities.front().mob().breeze();
        require(!after.recovering && !after.shoot && after.shoot_cooldown == 11, "ten plus final cooldown turn");
    }
}

CIRCUIT_TEST("llama spit travels before drag and gravity and remains in flight after a living hit") {
    for (auto game : games) for (bool gravity : {true, false}) {
        Field field(game);
        auto state = field.step();
        auto& spit = Field::add(state, {56.5, 70., 8.5});
        spit.set_kind(EntityKind::llama_spit);
        spit.velocity = {.25, 0, -.5};
        spit.fireball().no_gravity = !gravity;
        field.open(state);
        const auto one = field.step();
        const auto& a = one.overworld().entities.at(0);
        require(a.position == Vec3{56.75, 70., 8.} &&
                a.velocity == Vec3{.2475000023841858, gravity ? -.06 : 0., -.4950000047683716} &&
                a.fireball().launched && a.fireball().left_owner && !a.fireball().fire &&
                std::abs(a.fireball().yaw - 30.686995f) < .00001f, "first observed flight turn");
        field.open(one);
        const auto two = field.step();
        const auto& b = two.overworld().entities.at(0);
        require(b.position == Vec3{56.9975000023841858, gravity ? 69.94 : 70., 7.504999995231628} &&
                b.velocity.y == (gravity ? -.1194000005722046 : 0.), "second turn after recovery");
    }
    for (auto game : games) for (bool owner : {false, true}) {
        Field field(game);
        auto state = field.step();
        auto& llama = Field::add(state, {53.5, 64., 8.5});
        llama.set_kind(EntityKind::llama);
        llama.mob().no_ai = llama.mob().no_gravity = true;
        const auto uuid = llama.uuid;
        Field::add(state, {56.5, 64., 8.5});
        auto& shot = Field::add(state, {55.5, 65., 8.5});
        shot.set_kind(EntityKind::llama_spit);
        shot.velocity = {1.5, 0., 0.};
        if (owner) shot.fireball().owner = uuid;
        field.open(state);
        const auto result = field.step();
        const auto& bodies = result.overworld().entities;
        require(bodies.size() == 3 && bodies.at(1).creeper().health == (owner ? 19.f : 20.f) &&
                bodies.back().position == Vec3{57., 65., 8.5}, "only an attributed shot hurts");
        const auto events = field.strict->events();
        const auto event = std::ranges::find(events, TraceKind::llama_spit_hit, &TraceRecord::kind);
        require((event != events.end()) == owner && (!owner || (fireball_event::valid(*event) &&
                event->a == bodies[0].id.value && event->c == bodies[2].id.value)), "shooter and projectile");
    }
}

CIRCUIT_TEST("both wind charge bursts push without destroying a support or doing radial damage") {
    for (auto game : games) for (auto kind : {EntityKind::wind_charge, EntityKind::breeze_wind_charge}) {
        Field field(game);
        auto state = field.step({place({56, 63, 8}, blocks::stone()), SetGameRule{"mobGriefing", 1}});
        auto& actor = Field::add(state, {57.5, 64., 8.5});
        const auto health = actor.creeper().health;
        auto& charge = Field::add(state, {56.5, 64.5, 8.5});
        charge.set_kind(kind);
        charge.velocity = {0., -1., 0.};
        field.open(state);
        const auto after = field.step();
        const auto& bodies = after.overworld().entities;
        require(bodies.size() == 1 && bodies.front().creeper().health == health && bodies.front().velocity.x > 0.,
                "only a direct hit can hurt the adjacent actor");
        const auto events = field.strict->events();
        const auto hit = std::ranges::find(events, TraceKind::wind_burst, &TraceRecord::kind);
        require(hit != events.end() && events.end() - hit >= 2 && hit->a == charge.id.value &&
                hit->b == (kind == EntityKind::breeze_wind_charge) && wind_event::burst(*hit, hit[1]),
                "use the matching burst rather than a destructive explosion");
        auto wrong = hit[1];
        ++wrong.key.seq;
        require(!wind_event::burst(*hit, wrong), "an intervening record breaks the pairing");
        field.open(state);
        require(field.step() == after && field.strict->events() == events, "same pressure after recovery");
    }
}

CIRCUIT_TEST("player wind charges leave the held slot after the throw is accepted") {
    for (auto game : games) for (auto slot : {36, 45}) {
        Field field(game);
        const auto hand = static_cast<std::uint8_t>(slot);
        field.step({PlayerPresence{player, feet}, PlayerMode{player, 0},
                    SetPlayerSlot{player, hand, {items::wind_charge, 2}}});
        const auto state = field.step({PlayerWindCharge{player, hand, 0, 0, 42}});
        const auto& bodies = state.overworld().entities;
        require(bodies.size() == 1 && bodies.front().kind == EntityKind::wind_charge &&
                bodies.front().fireball().owner == circuit::entity::Uuid{player.hi, player.lo} &&
                state.players.front().slots[hand].count == 1, "flight and cost share a validated hand");
        const auto events = field.strict->events();
        const auto spawn = std::ranges::find(events, TraceKind::entity_spawned, &TraceRecord::kind);
        require(spawn != events.end() && events.end() - spawn >= 4 && spawn[3].kind == TraceKind::wind_throw &&
                spawn[3].a == bodies.front().id.value, "the throw sound follows the birth");
    }
}

CIRCUIT_TEST("airborne summons allocate a seeded body and preserve an explicit zero explosion power") {
    for (auto game : games) for (bool ghast : {false, true}) {
        Field field(game);
        field.step();
        const auto type = ghast ? GroundSpecies::ghast : GroundSpecies::blaze;
        SpawnGroundMob request{.species = type, .position = feet, .health = ghast ? 10.f : 20.f,
                               .no_ai = true, .no_gravity = true, .persistent = true};
        const auto first = field.step({request});
        const auto& actor = first.overworld().entities.at(0);
        require(actor.id.value == 1 && actor.kind == (ghast ? EntityKind::ghast : EntityKind::blaze) &&
                actor.has_active_kind(portal_rules) && !actor.has_active_kind(player_rules) &&
                !actor.mob().airborne().power, "seed exactly once after admission");
        field.open(first);
        request.ghast_power = ghast ? 9 : 1;
        require(field.refuses(request), "out-of-range or wrong-species power cannot consume an identity");
        request.ghast_power = 0;
        request.natural = true;
        request.no_ai = request.no_gravity = request.persistent = false;
        request.position.x += 4.;
        const auto next = field.step({request});
        const auto& wild = next.overworld().entities.back();
        require(wild.id.value == first.next_entity_id && wild.mob().follow_bonus &&
                wild.mob().airborne().power == (ghast ? 1 : 0), "default initialization retains its own power");
    }
}

CIRCUIT_TEST("spider summons retain explicit state and prepare attributes only for natural initialization") {
    for (auto game : games) for (bool cave : {false, true}) {
        Field field(game);
        field.step();
        SpawnSpider request{.position = feet, .health = cave ? 12.f : 16.f, .cave = cave};
        request.no_ai = request.no_gravity = request.silent = true;
        request.tags = {"web"};
        const auto state = field.step({request});
        const auto& e = state.overworld().entities.at(0);
        const auto kind = cave ? EntityKind::cave_spider : EntityKind::spider;
        require(e.kind == kind && e.seeded && e.has_active_kind(portal_rules) && !e.has_active_kind(player_rules) &&
                e.spider().no_ai && e.spider().silent && e.spider().health == request.health &&
                e.spider().tags.values().size() == 1 && !e.spider().follow_bonus, "explicit compound");
        field.open(state);
        request.natural = true;
        require(field.refuses(request), "do not mix defaults and explicit fields");
        request.no_ai = request.no_gravity = request.silent = false;
        request.tags.clear();
        request.position.x += 2;
        const auto natural = field.step({request});
        require(natural.overworld().entities.at(1).spider().follow_bonus.has_value(), "independent birth stream");
    }
}

CIRCUIT_TEST("spider wall contact latches before the upward impulse and clears on release or cold return") {
    for (auto game : games) for (auto kind : {EntityKind::spider, EntityKind::cave_spider}) {
        Field field(game);
        auto state = field.step({place({58, 64, 8}, blocks::stone()), place({58, 65, 8}, blocks::stone())});
        auto& spider = add_spider(state, kind);
        spider.velocity.x = 1.3;
        field.open(state);
        auto touch = field.step();
        auto& wall = touch.level(level).entities.front();
        require(wall.spider().climbing && wall.velocity.x == 0. && wall.velocity.y == -.08 * .98f &&
                wall.position.y == feet.y, "first contact without lift");
        wall.velocity.x = .53;
        field.open(touch);
        const auto lift = field.step();
        const auto& raised = lift.overworld().entities.front();
        require(raised.spider().climbing && raised.velocity.y == (.2 - .08) * .98f && !raised.fall_distance,
                "second contact starts climbing");
        field.open(lift);
        const auto released = field.step();
        const auto& clear = released.overworld().entities.front();
        require(!clear.spider().climbing && clear.position.y == raised.position.y + raised.velocity.y,
                "the first rising step no longer presses against the wall");
        field.open(lift);
        const auto cold = field.step({RemoveTicket{11}});
        field.open(cold);
        field.step({ticket(12, {3, 0}, 0)});
        const auto restored = field.step();
        const auto& returned = restored.overworld().entities.front();
        require(!returned.spider().climbing && returned.uuid == raised.uuid && returned.id != raised.id &&
                returned.velocity == raised.velocity, "drop the wall sensor but preserve velocity at actual reload");
    }
}

CIRCUIT_TEST("spider attack and trace 155 preserve difficulty, cave poison and cooldown") {
    for (auto game : games) for (auto kind : {EntityKind::spider, EntityKind::cave_spider}) {
        Field field(game);
        const auto start = field.step({PlayerPresence{player, feet}, PlayerMode{player, 0},
                                       place({56, 63, 8}, blocks::stone()), place({56, 63, 9}, blocks::stone())});
        for (std::uint8_t difficulty : {1, 2, 3}) {
            auto state = start;
            auto& body = add_spider(state, kind, {feet.x, feet.y, feet.z + 1.13});
            body.spider().activity.target = player;
            field.open(state);
            const auto first = field.step({SetDifficulty{difficulty}});
            const auto& life = first.players.front().avatar->living;
            const auto attack = of_kind(field.strict->events(), TraceKind::spider_attack);
            const auto poison = of_kind(field.strict->events(), TraceKind::spider_poison);
            require(attack.size() == 1 && attack.front().a == body.id.value &&
                    life.health == (difficulty == 3 ? 17.f : 18.f), "one close strike");
            const bool venom = kind == EntityKind::cave_spider && difficulty > 1;
            require(poison.size() == static_cast<std::size_t>(venom) && life.effects.empty() == !venom,
                    "ordinary spiders and easy difficulty cannot poison");
            if (venom) {
                const splash_effect::level effect{poison.front().c};
                require(effect.id() == 18 && !effect.amplifier() && effect.added() &&
                        effect.duration() == (difficulty == 3 ? 300 : 140), "trace carries the full poison duration");
            }
            field.open(first);
            const auto second = field.step();
            require(of_kind(field.strict->events(), TraceKind::spider_attack).empty() &&
                    second.overworld().entities.front().spider().activity.attack_delay == 19,
                    "an immediate reload cannot skip the delay");
        }
    }
}

CIRCUIT_TEST("spider aggro starts at light eleven and bright cells preserve an attacking player") {
    for (auto game : games) for (auto kind : {EntityKind::spider, EntityKind::cave_spider}) {
        Field field(game);
        auto base = field.step({PlayerPresence{player, feet}, PlayerMode{player, 0},
                                SetGameRule{"doDaylightCycle", 0}, place({56, 63, 8}, blocks::stone())});
        for (int brightness : {11, 12, 15}) {
            base.day_time = brightness == 15 ? 6000 : 18000;
            field.open(base);
            auto state = field.step({place({56 + 15 - brightness, 64, 9},
                                           brightness == 15 ? blocks::air() : registry_block("glowstone"))});
            auto& body = add_spider(state, kind, {feet.x, feet.y, feet.z + 1.13});
            body.own_random = LevelRandom(0).state();
            require(LevelRandom::from_state(body.own_random).next_int(10) == 0, "first target roll");
            field.open(state);
            const auto after = field.step();
            const auto& result = after.overworld().entities.front();
            const bool attacks = brightness < 12;
            require(result.spider().activity.target == (attacks ? player : PlayerKey{}) &&
                    (result.own_random == body.own_random) != attacks, "check light before using the search roll");
            require(of_kind(field.strict->events(), TraceKind::spider_attack).size() == std::size_t(attacks),
                    "light threshold applies to both body sizes");
            if (!attacks) {
                body.spider().activity.target = player;
                field.open(state);
                field.step();
                require(of_kind(field.strict->events(), TraceKind::spider_attack).size() == 1,
                        "a previously acquired attacker can still be struck in full daylight");
            }
        }
    }
}

CIRCUIT_TEST("an armed zombie applies its enchantments before difficulty and can trigger the player's armor") {
    for (auto game : games) for (int variant = 0; variant < 4; ++variant) {
        const bool armed = variant & 1;
        const bool armor = variant & 2;
        Field field(game);
        auto components = std::vector{std::byte{1}, std::byte{1}, std::byte{3}};
        if (field.bundle.protocol == 769) components.push_back(std::byte{1});
        const auto patch = ComponentPatch::make(field.bundle.protocol, {{10, components}}, {}, {});
        auto data = std::make_shared<GameData>();
        data->enchantments_of = [patch](const ComponentPatch& actual, bool stored) {
            std::vector<std::pair<std::uint32_t, std::int32_t>> result;
            if (!stored && actual == patch) result.emplace_back(1, 3);
            return result;
        };
        using namespace enchantments;
        auto& gear = data->enchantment_effects[1];
        gear.slots = slot_bit(equipment::Slot::chest) | slot_bit(equipment::Slot::mainhand);
        LevelValue extra;
        extra.a = 2;
        gear.damage.push_back({{enchantments::ValueOperation::Kind::add, extra, {}}, {}});
        EntityEffect thorns, wear;
        thorns.kind = EntityEffect::Kind::damage;
        thorns.damage_type = "minecraft:thorns";
        thorns.a.a = thorns.b.a = 3;
        wear.kind = EntityEffect::Kind::wear;
        wear.a.a = 2;
        gear.post_attack.push_back({Party::victim, Party::attacker, {thorns, wear}, {}});
        field.options.data = data;
        field.open(field.strict->dump());
        auto state = field.step({SetDayTime{18000}, PlayerPresence{player, feet}, PlayerMode{player, 0},
                                 place({56, 63, 8}, blocks::stone()), place({56, 63, 9}, blocks::stone())});
        if (armor) state.players.front().slots.at(6) = {items::iron_chestplate, 1, 0, patch};
        auto& source = Field::add(state, {feet.x, feet.y, feet.z + 1.13});
        source.set_kind(EntityKind::zombie);
        source.tick_count = 19;
        source.on_ground = true;
        auto& zombie = source.zombie();
        zombie.yaw = zombie.head_yaw = 180;
        zombie.activity.target = player;
        UndeadProfile held;
        held.equipment[0] = {items::wooden_sword, 1};
        if (armed) held.equipment[0].components = patch;
        require(zombie.loadout.set(held), "armed zombie");
        field.open(state);
        const auto result = field.step();
        const auto& user = result.players.front();
        const auto& mob = result.overworld().entities.front();
        const float expected = armor ? (armed ? 12.639999f : 14.72f) : (armed ? 12.f : 14.f);
        require(std::abs(user.avatar->living.health - expected) < .00001f &&
                user.slots.at(6).damage == (armor ? (armed ? 4 : 3) : 0), "ordinary wear plus the two point reply");
        require(of_kind(field.strict->events(), TraceKind::player_thorns).size() == unsigned(armor) &&
                (mob.undead().health < 20) == armor && mob.undead().loadout.get().equipment[0].damage == 0,
                "a reflected wound does not recurse through an enchanted weapon");
    }
}

CIRCUIT_TEST("a lethal Thorns reply prevents a second swing at a nearby golem in the same turn") {
    for (auto game : games) for (auto kind : {EntityKind::zombie, EntityKind::spider, EntityKind::zoglin}) {
        Field field(game);
        auto bytes = std::vector{std::byte{1}, std::byte{1}, std::byte{3}};
        if (field.bundle.protocol == 769) bytes.push_back(std::byte{1});
        const auto patch = ComponentPatch::make(field.bundle.protocol, {{10, bytes}}, {}, {});
        auto data = std::make_shared<GameData>();
        data->enchantments_of = [patch](const ComponentPatch& actual, bool stored) {
            std::vector<std::pair<std::uint32_t, std::int32_t>> values;
            if (!stored && actual == patch) values.emplace_back(1, 3);
            return values;
        };
        using namespace enchantments;
        auto& gear = data->enchantment_effects[1];
        gear.slots = slot_bit(equipment::Slot::chest);
        EntityEffect thorns;
        thorns.kind = EntityEffect::Kind::damage;
        thorns.damage_type = "minecraft:thorns";
        thorns.a.a = thorns.b.a = 3.f;
        gear.post_attack.push_back({Party::victim, Party::attacker, {thorns}, {}});
        field.options.data = data;
        field.open(field.strict->dump());
        auto state = field.step({SetDayTime{18000}, PlayerPresence{player, feet}, PlayerMode{player, 0},
                                 place({56, 63, 8}, blocks::stone()), place({56, 63, 9}, blocks::stone())});
        state.players.front().slots.at(6) = {items::iron_chestplate, 1, 0, patch};
        auto& source = Field::add(state, {feet.x, feet.y, feet.z + 1.13});
        source.set_kind(kind);
        source.on_ground = true;
        source.tick_count = 3; // The spider's next turn is a search turn.
        const auto prepare = [](auto& mob) {
            mob.health = 1.f;
            mob.activity.target = player;
        };
        if (source.undead_family()) prepare(source.undead());
        else prepare(source.hostile_mob());
        ground_actor(state, EntityKind::iron_golem, {feet.x, feet.y, feet.z + 2.4}).mob().no_ai = true;
        field.open(state);
        const auto after = field.step();
        const auto& corpse = after.overworld().entities.front();
        const auto& activity = corpse.undead_family() ? corpse.undead().activity : corpse.hostile_mob().activity;
        require(of_kind(field.strict->events(), TraceKind::player_thorns).size() == 1 &&
                !(corpse.undead_family() ? corpse.undead().health : corpse.hostile_mob().health), "lethal reply");
        require(!activity.hunting() && !activity.attack_delay &&
                (!corpse.uses_mob_payload() || corpse.mob().victim == circuit::entity::Uuid{}) &&
                after.overworld().entities.at(1).mob().health == 100.f, "no further target or blow");
        field.open(after);
    }
}

CIRCUIT_TEST("mixed sweep damages the player and the creature in either order") {
    constexpr PlayerKey second{44, 52};
    for (auto game : games) for (bool player_first : {false, true}) {
        Field field(game);
        auto bytes = std::vector{std::byte{1}, std::byte{1}, std::byte{3}};
        if (field.bundle.protocol == 769) bytes.push_back(std::byte{1});
        const auto patch = ComponentPatch::make(field.bundle.protocol, {{10, bytes}}, {}, {});
        auto data = std::make_shared<GameData>();
        data->enchantments_of = [patch](const ComponentPatch& actual, bool stored) {
            std::vector<std::pair<std::uint32_t, std::int32_t>> values;
            if (!stored && actual == patch) values.emplace_back(1, 3);
            return values;
        };
        auto& rule = data->enchantment_effects[1];
        rule.slots = enchantments::slot_bit(equipment::Slot::mainhand);
        enchantments::LevelValue extra;
        extra.a = 2.f;
        rule.damage.push_back({{enchantments::ValueOperation::Kind::add, extra, {}}, {}});
        auto& ratio = rule.attributes.emplace_back();
        ratio.attribute = attributes::Attribute::sweeping_damage_ratio;
        ratio.ids[0] = "sweeping_edge";
        ratio.amount.a = .75f;
        field.options.data = data;
        field.open(field.strict->dump());
        auto ready = field.step({PlayerPresence{player, feet}, PlayerMode{player, 0},
            PlayerPresence{second, {feet.x + 1.1, feet.y, feet.z + 2}}, PlayerMode{second, 0},
            SetPlayerSlot{player, 36, {items::netherite_sword, 1, 0, patch}}});
        ready.players.front().avatar->on_ground = true;
        auto& body = Field::add(ready, {feet.x, feet.y, feet.z + 2});
        const CommandBody attack = player_first ? CommandBody{PlayerAttack{player, second, 40}} :
                                                 CommandBody{PlayerAttackAnimal{player, body.id, 40}};
        field.open(ready);
        const auto hit = field.step({attack});
        const auto player_hits = of_kind(field.strict->events(), TraceKind::player_strike);
        const auto mob_hits = of_kind(field.strict->events(), TraceKind::hostile_hurt);
        require(player_hits.size() == 1 && mob_hits.size() == 1 &&
                bool(player_hits.front().c & strike::secondary) != player_first &&
                bool(mob_hits.front().c & strike::secondary) == player_first, "one secondary contact per swing");
        require(hit.overworld().entities.front().creeper().health == (player_first ? 11.f : 10.f) &&
                hit.players.back().avatar->living.health == (player_first ? 10.f : 11.f) &&
                hit.players.front().slots.at(36).damage == 1, "single wear, ten primary and nine secondary");
    }
}

CIRCUIT_TEST("a mob armor response charges only the worn piece and can outlive a lethal strike") {
    for (auto game : games) for (bool lethal : {false, true}) {
        Field field(game);
        auto bytes = std::vector{std::byte{1}, std::byte{1}, std::byte{7}};
        if (field.bundle.protocol == 769) bytes.push_back(std::byte{1});
        const auto patch = ComponentPatch::make(field.bundle.protocol, {{10, bytes}}, {}, {});
        auto data = std::make_shared<GameData>();
        data->enchantments_of = [patch](const ComponentPatch& actual, bool stored) {
            std::vector<std::pair<std::uint32_t, std::int32_t>> result;
            if (!stored && actual == patch) result.emplace_back(1, 7);
            return result;
        };
        using namespace enchantments;
        auto& rule = data->enchantment_effects[1];
        rule.slots = slot_bit(equipment::Slot::chest);
        EntityEffect thorns, wear;
        thorns.kind = EntityEffect::Kind::damage;
        thorns.damage_type = "minecraft:thorns";
        thorns.a.a = thorns.b.a = 3.f;
        wear.kind = EntityEffect::Kind::wear;
        wear.a.a = 2.f;
        rule.post_attack.push_back({Party::victim, Party::attacker, {thorns, wear}, {}});
        field.options.data = data;
        field.open(field.strict->dump());
        auto ready = field.step({PlayerPresence{player, feet}, PlayerMode{player, 0}, SetDayTime{18000},
                                 SetPlayerSlot{player, 36, {items::netherite_sword, 1}}});
        auto& body = Field::add(ready, {feet.x, feet.y, feet.z + 2});
        body.set_kind(EntityKind::zombie);
        auto& z = body.undead();
        z.persistent = z.no_ai = true;
        z.health = lethal ? 1.f : 20.f;
        UndeadProfile profile;
        profile.equipment[4] = {items::iron_chestplate, 1, 0, patch};
        require(z.loadout.set(profile), "prepare thorns");
        const auto attack = PlayerAttackAnimal{player, body.id, 40};
        field.open(ready);
        const auto result = field.step({attack});
        require(of_kind(field.strict->events(), TraceKind::armor_thorns).size() == 1 &&
                result.players.front().avatar->living.health == 17.f, "one reply even on death");
        if (!lethal)
            require(result.overworld().entities.front().undead().loadout.get().equipment[4].damage == 2,
                    "the reply costs exactly two points of wear");
    }
}

CIRCUIT_TEST("mace smash keeps the three fall bands, the threshold and armor effectiveness independent") {
    using namespace circuit::gameplay;
    require(damage::smash_bonus(1.5f, 2.f) == 0 && damage::smash_bonus(2, 0) == 8 &&
            damage::smash_bonus(3, 0) == 12 && damage::smash_bonus(4, 0) == 14 &&
            damage::smash_bonus(8, 0) == 22 && damage::smash_bonus(9, 0) == 23, "fall bands");
    const float base = damage::charged_damage(6, .015f);
    require(std::abs(damage::melee_damage(base + damage::smash_bonus(4, 1), 5, .015f, false) - 19.27608f) < .00001f,
            "density follows the entire fall even on a weak hit, smite follows charge");
    require(damage::melee_damage(6 + damage::smash_bonus(5, 1.5f), 0, 1, true) == 44.25f,
            "critical multiplier includes density");
    require(damage::after_armor(30, 20, 0) == 24 && damage::after_armor(30, 20, 0, -.45f) == 30 &&
            std::abs(damage::after_armor(10, 20, 0, -.15f) - 5.5f) < .00001f, "breach changes only the effective fraction");
    const auto first = circuit::gameplay::detail::mace::impulse({}, {1, 0, 0}, 0, false);
    const auto heavy = circuit::gameplay::detail::mace::impulse({}, {1, 0, 0}, 0, true);
    const auto partial = circuit::gameplay::detail::mace::impulse({}, {-2, 0, 0}, .25, false);
    require(first && heavy && partial && first->x == 1.7499999701976776 && first->y == .7f &&
            heavy->x == 2 * first->x && heavy->y == first->y && partial->x == -.7874999865889549 &&
            !circuit::gameplay::detail::mace::impulse({}, {0, 0, 3.5}, 0, true) &&
            !circuit::gameplay::detail::mace::impulse({}, {1, 0, 0}, 1, true), "radius, heavy threshold and resistance");
}

CIRCUIT_TEST("successful mace hits clear the fall once, with a separate Wind Burst threshold") {
    for (auto game : games) for (const auto distance : {1.5, 2., 5., 5.01}) {
        Field field(game);
        auto components = std::vector{std::byte{1}, std::byte{1}, std::byte{2}};
        if (field.bundle.protocol == 769) components.push_back(std::byte{1});
        const auto patch = ComponentPatch::make(field.bundle.protocol, {{10, components}}, {}, {});
        auto data = std::make_shared<GameData>();
        data->enchantments_of = [patch](const ComponentPatch& actual, bool stored) {
            std::vector<std::pair<std::uint32_t, std::int32_t>> values;
            if (!stored && actual == patch) values.emplace_back(1, 2);
            return values;
        };
        auto& rule = data->enchantment_effects[1];
        rule.slots = enchantments::slot_bit(equipment::Slot::mainhand);
        auto& wind = rule.burst.emplace();
        wind.radius = 3.5f;
        wind.minimum_fall = 1.5f;
        wind.knockback.a = 1.75f;
        field.options.data = data;
        field.open(field.strict->dump());
        auto ready = field.step({PlayerPresence{player, feet}, PlayerMode{player, 0},
                                 SetPlayerSlot{player, 36, {items::mace, 1, 0, patch}}});
        auto& actor = *ready.players.front().avatar;
        actor.on_ground = false;
        actor.fall_distance = distance;
        auto& target = Field::add(ready, {feet.x, feet.y, feet.z + 2});
        target.on_ground = true;
        const auto attack = PlayerAttackAnimal{player, target.id, 40};
        field.open(ready);
        const auto hit = field.step({attack});
        const auto slam = of_kind(field.strict->events(), TraceKind::mace_slam);
        const auto burst = of_kind(field.strict->events(), TraceKind::weapon_burst);
        const auto strikes = of_kind(field.strict->events(), TraceKind::hostile_hurt);
        const bool falling = distance > 1.5;
        require(strikes.size() == 1 && bool(strikes[0].c & strike::mob_smash) == falling &&
                bool(strikes[0].c & strike::critical) && hit.players.front().slots[36].damage == 1, "critical primary");
        require(burst.size() == 1 && slam.size() == unsigned(falling), "wind already fires at exactly 1.5");
        if (falling) require(slam.front().c == (distance > 5 ? 2u : 1u) &&
                             hit.players.front().avatar->fall_distance == 0., "ground cue and fall reset");
    }
}

CIRCUIT_TEST("a lethal first strike cooks the beef and rolls Looting independently for both pools") {
    constexpr std::array leather{4, 2, 3, 3}, beef{1, 1, 3, 4}, next{903, 182, 167, 839};
    for (auto game : games) for (int i = 0; i < 4; ++i) {
        Field field(game);
        auto data = std::make_shared<GameData>();
        data->looting = 1;
        data->smelts_loot = {2};
        data->enchantment_level = [](const ItemStack& stack, std::uint32_t id) -> long {
            return stack.item != items::mace ? 0 : id == 1 ? 3 : id == 2 ? 1 : 0;
        };
        field.options.data = data;
        field.open(field.strict->dump());
        auto ready = field.step({SetGameRule{"doMobLoot", 1}, PlayerPresence{player, feet},
                                 PlayerMode{player, 0}, SetPlayerSlot{player, 36, {items::mace, 1}}});
        auto& actor = *ready.players.front().avatar;
        actor.on_ground = false;
        actor.fall_distance = 4;
        auto& world = ready.level(level);
        world.sequences.emplace_back("minecraft:entities/cow", RandomSequence::create(0, {}, {i, false, false}));
        auto& e = world.entities.emplace_back(EntityKind::cow);
        e.assign_spawn_id({ready.next_entity_id++});
        e.position = {feet.x, feet.y, feet.z + 2};
        e.uuid = {21, e.id.value};
        e.seeded = true;
        e.own_random = LevelRandom(24).state();
        e.animal().no_gravity = e.animal().timers.no_ai = true;
        const auto attack = PlayerAttackAnimal{player, e.id, 40};
        field.open(ready);
        const auto result = field.step({attack});
        std::vector<ItemStack> stacks;
        for (const auto& body : result.overworld().entities)
            if (body.kind == EntityKind::item) stacks.push_back(body.item().stack);
        require(stacks.size() == 2 && stacks[0] == ItemStack{items::leather, static_cast<std::uint8_t>(leather[i])} &&
                stacks[1] == ItemStack{items::cooked_beef, static_cast<std::uint8_t>(beef[i])}, "two independent pools");
        auto stream = result.overworld().sequences.front().second;
        require(stream.next_int(1024) == next[i], "cow loot continuation");
    }
}

CIRCUIT_TEST("spider Bane applies the selected damage and clocks one slow effect on a direct strike") {
    for (auto game : games) for (auto kind : {EntityKind::spider, EntityKind::cave_spider}) {
        Field field(game);
        auto components = std::vector{std::byte{1}, std::byte{1}, std::byte{2}};
        if (field.bundle.protocol == 769) components.push_back(std::byte{1});
        const auto patch = ComponentPatch::make(field.bundle.protocol, {{10, components}}, {}, {});
        const auto data = std::make_shared<GameData>();
        data->bane_of_arthropods = 1;
        data->enchantments_of = [patch](const ComponentPatch& actual, bool stored) {
            std::vector<std::pair<std::uint32_t, std::int32_t>> values;
            if (!stored && actual == patch) values.emplace_back(1, 2);
            return values;
        };
        auto& rules = data->enchantment_effects[1];
        rules.slots = enchantments::slot_bit(equipment::Slot::mainhand);
        enchantments::DamageRequirement arthropod;
        arthropod.kind = enchantments::DamageRequirement::Kind::entity;
        arthropod.entities = {"minecraft:cave_spider", "minecraft:spider"};
        enchantments::LevelValue amount;
        amount.kind = enchantments::LevelValue::Kind::linear;
        amount.a = amount.b = 2.5f;
        rules.damage.push_back({{enchantments::ValueOperation::Kind::add, amount, {}}, arthropod});
        field.options.data = data;
        field.open(field.strict->dump());
        auto ready = field.step({PlayerPresence{player, feet}, PlayerMode{player, 0},
                                 place({56, 63, 8}, blocks::stone()),
                                 SetPlayerSlot{player, 36, {items::wooden_sword, 1, 0, patch}}});
        auto& spider = add_spider(ready, kind, {feet.x, feet.y, feet.z + 2});
        spider.spider().no_ai = spider.spider().no_gravity = true;
        const auto attack = PlayerAttackAnimal{player, spider.id, 30};
        field.open(ready);
        const auto hit = field.step({attack});
        const auto& target = hit.overworld().entities.at(0);
        const auto events = of_kind(field.strict->events(), TraceKind::spider_hurt);
        require(events.size() == 1 && (events[0].c & strike::enchanted) &&
                target.spider().health == (kind == EntityKind::spider ? 7.f : 3.f),
                "wood plus five points on either species");
        const auto& effects = target.animal_effects();
        require(effects.size() == 1 && effects[0].id == 1 && effects[0].levels.front().amplifier == 3 &&
                effects[0].levels.front().duration >= 29 && effects[0].levels.front().duration <= 39,
                "the first tick consumes one of the original thirty to forty turns");
        const auto& sword = hit.players.front().slots.at(36);
        require(sword.components == patch && sword.damage == 1, "keep the enchantments through wear");
        field.open(hit);
        const auto repeat = field.step({attack});
        const auto& protected_body = repeat.overworld().entities.at(0);
        require(protected_body.spider().health == target.spider().health &&
                protected_body.own_random == target.own_random && repeat.players.front().slots.at(36) == sword,
                "a rejected repeat consumes neither a draw nor durability");

        auto group = ready;
        group.players.front().avatar->on_ground = true;
        auto& swept = add_spider(group, EntityKind::cave_spider, {feet.x + 1.15, feet.y, feet.z + 2});
        swept.spider().no_ai = swept.spider().no_gravity = true;
        swept.own_random = LevelRandom(8642).state();
        Field::add(group, {feet.x - 1.15, feet.y, feet.z + 2});
        field.open(group);
        const auto sweep = field.step({attack});
        const auto& side = sweep.overworld().entities.at(1);
        const auto& bystander = sweep.overworld().entities.at(2);
        const auto hits = of_kind(field.strict->events(), TraceKind::spider_hurt);
        require(hits.size() == 2 && (hits[0].c & strike::enchanted) && (hits[1].c & strike::secondary) &&
                !(hits[1].c & strike::enchanted), "only the primary has an enchanted hit animation");
        require(side.spider().health == 6.f && side.animal_effects().size() == 1 &&
                side.animal_effects().front().id == 1 && side.animal_effects().front().levels.front().amplifier == 3 &&
                side.animal_effects().front().levels.front().duration >= 29 &&
                side.animal_effects().front().levels.front().duration <= 39,
                "a side target takes one plus five and rolls slowness independently");
        require(bystander.creeper().health == 19.f && bystander.animal_effects().empty(),
                "non-arthropods receive just the sweep");

        data->bane_of_arthropods = 2;
        field.open(ready);
        const auto mismatch = field.step({attack});
        const auto& ordinary = mismatch.overworld().entities.at(0);
        require(ordinary.spider().health == target.spider().health && ordinary.animal_effects().empty(),
                "matching damage is independent of the enchantment id that supplies slowness");

        data->bane_of_arthropods = 1;
        auto& other = data->enchantment_effects[2];
        other.slots = enchantments::slot_bit(equipment::Slot::mainhand);
        enchantments::LevelValue sharp;
        sharp.a = 2.f;
        other.damage.push_back({{enchantments::ValueOperation::Kind::add, sharp, {}}, {}});
        enchantments::EntityEffect ignite;
        ignite.kind = enchantments::EntityEffect::Kind::ignite;
        ignite.a.a = 8.f;
        other.post_attack.push_back({enchantments::Party::attacker, enchantments::Party::victim, {ignite}, {}});
        data->enchantments_of = [patch](const ComponentPatch& actual, bool stored) {
            std::vector<std::pair<std::uint32_t, std::int32_t>> values;
            if (!stored && actual == patch) values = {{1, 2}, {2, 3}};
            return values;
        };
        field.open(group);
        const auto mixed = field.step({attack});
        const auto& mobs = mixed.overworld().entities;
        require(mobs.at(0).spider().health == target.spider().health - 2.f &&
                mobs.at(1).spider().health == 4.f && mobs.at(2).creeper().health == 17.f,
                "primary and sweep each add the common damage once");
        require(mobs.at(0).spider().activity.arrow_fire == 159 &&
                mobs.at(1).spider().activity.arrow_fire == 159 && mobs.at(2).creeper().activity.arrow_fire == 159 &&
                mobs.at(1).animal_effects().size() == 1 && mobs.at(2).animal_effects().empty(),
                "fire reaches all three, slowness only the two arthropods");
    }
}

CIRCUIT_TEST("ground roaming continues a one-block jump through a warm restart") {
    for (auto game : games) {
        Field field(game);
        auto state = field.step({place({56, 63, 8}, blocks::stone()), place({56, 64, 9}, blocks::stone()),
                                 place({56, 64, 10}, blocks::stone()), place({56, 64, 11}, blocks::stone())});
        auto& e = Field::add(state, {56.5, 64, 8.75});
        e.set_kind(EntityKind::endermite);
        e.on_ground = true;
        require(e.set_ground_roam(GroundRoam{{56, 65, 10}, 0, 0}), "a previous idle choice");
        field.open(state);
        const auto jump = field.step();
        const auto& first = jump.overworld().entities.at(0);
        require(first.ground_roam() && first.ground_roam()->heading == 8 && !first.on_ground &&
                first.position.y == 64. + .42f, "takeoff toward positive Z");
        const auto next = field.step();
        const auto top = field.step();
        const auto forward = field.bundle.protocol == 769 ? .25f * .98f : .25f;
        const auto& upper = top.overworld().entities.at(0);
        require(upper.position.y > 65 && upper.velocity.z == static_cast<double>(forward) * .02f * .91f,
                "air input resumes after the side contact");
        field.open(jump);
        require(field.step() == next && field.step() == top, "same steering after resuming in midair");
        WorldDump finish;
        for (int i = 0; i < 16; ++i) finish = field.step();
        const auto& landed = finish.overworld().entities.at(0);
        require(landed.position.y == 65 && landed.position.z >= 9 && landed.on_ground,
                "landed on the raised support");
    }
}

CIRCUIT_TEST("ground roaming rejects hazards, stops when the player is acquired and expires by actor age") {
    for (auto game : games) {
        Field field(game);
        auto state = field.step({place({56, 63, 8}, blocks::stone()), place({56, 63, 9}, circuit::gameplay::lava_source()),
                                 place({56, 63, 10}, blocks::stone()), place({56, 63, 7}, blocks::stone())});
        auto& e = Field::add(state);
        e.set_kind(EntityKind::endermite);
        e.on_ground = true;
        const GroundRoam trip{{56, 64, 10}, 0, 8};
        require(e.set_ground_roam(trip), "cached route before the ground changed");
        field.open(state);
        const auto unsafe = field.step();
        const auto& waiting = unsafe.overworld().entities.at(0);
        require(!waiting.ground_roam() && waiting.position == feet, "no detour over unsupported ground");
        e.tick_count = GroundRoam::limit - 1;
        field.open(state);
        const auto expired = field.step({place({56, 63, 9}, blocks::stone())});
        require(!expired.overworld().entities.at(0).ground_roam() &&
                expired.overworld().entities.at(0).position == feet, "the deadline precedes movement");
        e.tick_count = 0;
        e.own_random = LevelRandom(0).state();
        field.open(state);
        const Vec3 near{feet.x, feet.y, feet.z - 1};
        const auto acquired = field.step({PlayerPresence{player, near}, PlayerMode{player, 0}});
        const auto& facing = acquired.overworld().entities.at(0);
        require((!facing.ground_roam() || facing.ground_roam()->goal != trip.goal) &&
                facing.endermite().activity.target == player, "a target preempts the idle route");
    }
}

CIRCUIT_TEST("ground roaming spiders launch from rest at both measured leap boundaries") {
    for (auto game : games) for (auto kind : {EntityKind::spider, EntityKind::cave_spider}) {
        Field field(game);
        auto base = field.step({PlayerPresence{player, feet}, PlayerMode{player, 0},
                                SetGameRule{"doDaylightCycle", 0}, place({56, 63, 8}, blocks::stone())});
        base.day_time = 18000;
        for (const auto distance : {1.99, 2., 3., 4., 4.01}) {
            auto state = base;
            auto& e = add_spider(state, kind, {feet.x, feet.y, feet.z + distance});
            e.on_ground = true;
            e.own_random = LevelRandom(0).state();
            e.spider().activity.target = player;
            require(!LevelRandom::from_state(e.own_random).next_int(5), "choose the jump given eligibility");
            field.open(state);
            const auto after = field.step();
            const auto& launched = after.overworld().entities.at(0);
            if (distance < 2 || distance > 4) {
                require(launched.position.y == feet.y && launched.own_random == e.own_random,
                        "outside either bound, skip the draw");
                continue;
            }
            require(launched.position.y == feet.y + .4f && launched.position.z == e.position.z - .4 &&
                    launched.velocity.y == (.4f - .08) * .98f && launched.velocity.z == -.4 * (.6f * .91f) &&
                    !launched.on_ground && !launched.spider().climbing, "first leap step and ground friction");
            const auto coast = field.step();
            field.open(after);
            require(field.step() == coast, "reopening in flight does not launch twice");
        }
    }
}

CIRCUIT_TEST("ground roaming spiders can lose a lit target but retain recent retaliation") {
    for (auto game : games) for (auto kind : {EntityKind::spider, EntityKind::cave_spider}) {
        Field field(game);
        auto state = field.step({PlayerPresence{player, feet}, PlayerMode{player, 0},
                                 SetGameRule{"doDaylightCycle", 0}, place({56, 63, 8}, blocks::stone()),
                                 place({59, 64, 9}, registry_block("glowstone"))});
        state.day_time = 18000;
        auto& body = add_spider(state, kind, {feet.x, feet.y, feet.z + 1.13});
        body.own_random = LevelRandom(18).state();
        body.spider().activity.target = player;
        require(!LevelRandom::from_state(body.own_random).next_int(100), "choose to disengage at twelve");
        field.open(state);
        const auto after = field.step();
        require(after.overworld().entities.at(0).spider().activity.target == PlayerKey{} &&
                of_kind(field.strict->events(), TraceKind::spider_attack).empty(), "quit before the next strike");
        body.spider().player_credit = 25;
        field.open(state);
        const auto defended = field.step();
        require(defended.overworld().entities.at(0).spider().activity.target == player &&
                of_kind(field.strict->events(), TraceKind::spider_attack).size() == 1, "recent damage preserves focus");
    }
}


CIRCUIT_TEST("enderman timers retain intrinsic anger, cargo and the cold hurt display without a target") {
    for (auto game : games) {
        Field field(game);
        auto initial = field.step();
        auto& subject = Field::add(initial);
        subject.set_kind(EntityKind::enderman);
        auto& m = subject.mob();
        m.no_ai = m.no_gravity = m.persistent = true;
        m.anger_time = 90;
        m.enderman.carried = blocks::stone();
        m.enderman.restored_hurt = 8;
        field.open(initial);
        for (unsigned i = 0; i < 3; ++i) field.step();
        const auto hot = field.step();
        auto finish = [&] {
            for (unsigned i = 0; i < 4; ++i) field.step();
            return field.step();
        };
        const auto result = finish();
        const auto& first = hot.overworld().entities.at(0).mob();
        const auto& last = result.overworld().entities.at(0).mob();
        require(first.anger_time == 86 && first.enderman.restored_hurt == 4 && !first.hurt_time &&
                last.anger_time == 81 && !last.enderman.restored_hurt && !last.hurt_time &&
                last.enderman.carried == blocks::stone(), "nine active turns and no false damage cooldown");
        field.open(hot);
        require(finish() == result, "mid-clock restore has the same continuation");
    }
}

} // namespace
