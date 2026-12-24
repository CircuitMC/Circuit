// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/gameplay/animal.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/throwable.hpp>
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;

struct Launch {
    const VersionBundle& bundle;
    DimensionId level;
    Admissions admit;
    rt::EngineOptions options;
    std::unique_ptr<rt::Engine> strict, oracle;

    Launch(const char* game, DimensionId host, bool splash = true)
        : bundle(**BundleRegistry::select_for_replay(game, portal_rules)), level(host) {
        WorldDump seed;
        seed.entity_namespace = circuit::entity::Uuid{41, 82};
        seed.next_entity_id = 1;
        if (splash) {
            auto data = std::make_shared<GameData>();
            data->splash_effects_of = [](const ItemStack&) { return GameData::SplashEffects{}; };
            options.data = std::move(data);
        }
        open(seed);
        step({ticket(22, {}, 0)});
    }
    void open(const WorldDump& source) {
        strict = rt::strict_engine_factory()(bundle, 53, options, &source);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 53, options, &source);
        require(strict->dump() == oracle->dump(), "same recovered launch state");
    }
    WorldDump step(std::vector<CommandBody> bodies = {}) {
        TickInput input{strict->time() + 1, admit(std::move(bodies), [&](std::size_t) { return level; })};
        const auto decoded = decode_tick_input(encode_tick_input(input));
        require(decoded == input, "the recorded input keeps every launch field");
        strict->advance(input.commands);
        oracle->advance(decoded->commands);
        const auto state = strict->dump();
        const auto other = oracle->dump();
        require(state == other && digest(state) == digest(other) && strict->trace() == oracle->trace() &&
                strict->events() == oracle->events() && strict->changes() == oracle->changes() &&
                strict->persistence() == oracle->persistence(), "same replay, changes and private streams");
        return state;
    }
};

SummonEntity summon(std::string_view name, int protocol, double x) {
    const auto spec = summoned_throw(name, protocol).value();
    SummonEntity result{std::string(spec.type), {x, 55, 3.5}, {.125, .25, .5}};
    auto& p = result.projectile.emplace();
    p.yaw = 12.5f;
    p.pitch = -7.25f;
    p.tags = {"test", "ordered tag"};
    p.item = named(spec.item, 1, "flight", 0, protocol);
    return result;
}

// Its id gives an entity its random stream; a snowball's or an arrow's starts
// at its first draw.
bool own_stream(const Entity& e) {
    if (e.kind == EntityKind::snowball || e.kind == EntityKind::arrow) return !e.seeded;
    return e.seeded && e.own_random == circuit::gameplay::animal::birth_random(e.id);
}

const SnowballThrow& launch_data(const Entity& e) {
    return (e.kind == EntityKind::snowball ? e.snowball().thrown :
            e.kind == EntityKind::egg ? e.egg().thrown :
            e.kind == EntityKind::experience_bottle ? e.experience_bottle().thrown :
            e.kind == EntityKind::ender_pearl ? e.ender_pearl().thrown : e.splash().thrown).value();
}

CIRCUIT_TEST("ownerless summon records share the dispenser bodies and advance from their own explicit flags") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto level : {DimensionId::overworld, DimensionId::the_nether, DimensionId::the_end}) {
            Launch lane(game, level);
            const int v = lane.bundle.protocol;
            std::vector<CommandBody> commands;
            int index{};
            for (const auto name : {"snowball", "egg", "experience_bottle", "ender_pearl",
                                    v == 769 ? "potion" : "splash_potion"}) {
                auto c = summon(name, v, 2.5 + index * 2);
                auto& shot = *c.projectile;
                shot.launched = index & 1;
                shot.left_owner = index & 2;
                if (v == 772 && index == 1) shot.item.item = items::blue_egg;
                commands.emplace_back(std::move(c));
                ++index;
            }
            const auto state = lane.step(commands);
            require(state.level(level).entities.size() == commands.size(), "all five types use the selected level");
            for (std::size_t i = 0; i < commands.size(); ++i) {
                const auto& c = circuit::contracts::get<SummonEntity>(commands[i]);
                const auto& e = state.level(level).entities.at(i);
                const auto at = lane.strict->appearance(level, e.id);
                require(at && at == lane.oracle->appearance(level, e.id) && own_stream(*at) &&
                        at->position == c.position && at->velocity == c.velocity &&
                        std::ranges::equal(at->projectile_tags().values(), c.projectile->tags),
                        "the appearance precedes movement and retains all tags");
                const auto& shot = launch_data(*at);
                require(shot.ownerless && shot.owner == PlayerKey{} && shot.projectile == c.projectile->item &&
                        shot.yaw == 12.5f && shot.pitch == -7.25f && shot.launched == c.projectile->launched &&
                        shot.left_owner == c.projectile->left_owner && shot.extinguished == (v == 769 && shot.launched),
                        "single carried item and the two independent launch flags");
            }
            const auto next = lane.step();
            lane.open(state);
            require(lane.step() == next, "the next turn replays after a cold restore");
            for (const auto& e : next.level(level).entities) {
                const auto& shot = launch_data(e);
                require(shot.launched && shot.left_owner && !shot.extinguished &&
                        (e.kind != EntityKind::ender_pearl || !e.ender_pearl().ticket_delay),
                        "first turn clears the zero-fire exception without creating a pearl ticket");
            }
        }
    }
}

CIRCUIT_TEST("summon checks the stack, active payload and destination before spending a random draw or entity id") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Launch bad(game, DimensionId::overworld, false);
        Launch good(game, DimensionId::overworld, false);
        const auto v = bad.bundle.protocol;
        auto wrong = summon("egg", v, 2);
        wrong.projectile->item = {v == 769 ? items::blue_egg : items::snowball, 1};
        const auto unloaded = summon("snowball", v, 888);
        const auto inactive = summon(v == 769 ? "potion" : "splash_potion", v, 4);
        const auto refused = bad.step({wrong, unloaded, inactive});
        require(refused == good.step() && refused.overworld().entities.empty() &&
                std::ranges::count(bad.strict->events(), TraceKind::command_rejected, &TraceRecord::kind) == 3,
                "a failed summon leaves the world and launch sequence untouched");
        const SummonEntity legacy{"minecraft:snowball", {4, 48, 4}, {}};
        const auto after = bad.step({legacy, summon("snowball", v, 6)});
        const auto& list = after.overworld().entities;
        require(list.size() == 2 && !list[0].snowball().thrown && list[1].snowball().thrown->ownerless,
                "a historical tag 23 snowball still has no extended payload");
    }
}

SummonEntity flight(std::string_view name, int protocol, double x) {
    auto c = summon(name, protocol, x);
    auto& state = *c.projectile;
    state.flight.emplace();
    state.item.components = {};
    return c;
}

CIRCUIT_TEST("summon keeps independent clocks for arrows, tridents and rockets through replay and cold restart") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto level : {DimensionId::overworld, DimensionId::the_nether, DimensionId::the_end}) {
            Launch lane(game, level);
            const auto v = lane.bundle.protocol;
            auto arrow = flight("arrow", v, 1);
            arrow.projectile->left_owner = true;
            auto& a = *arrow.projectile->flight;
            a.damage = 14.125;
            a.pickup = 1;
            a.critical = true;
            a.weapon = {items::bow, 1, 7};
            auto spectral = flight("spectral_arrow", v, 4);
            spectral.projectile->launched = true;
            auto& s = *spectral.projectile->flight;
            s.duration = 100;
            s.damage = 4.75;
            s.pickup = 2;
            s.fire = 3;
            auto spear = flight("trident", v, 7);
            spear.projectile->item.damage = 7;
            spear.projectile->left_owner = true;
            spear.projectile->flight->pickup = 1;
            auto spent = flight("trident", v, 9);
            spent.projectile->flight->dealt_damage = true;
            spent.projectile->flight->pickup = 2;
            auto rocket = flight("firework_rocket", v, 12);
            rocket.projectile->item.count = 3;
            rocket.projectile->flight->angled = true;
            rocket.projectile->flight->life = 7;
            rocket.projectile->flight->lifetime = 31;
            const auto initial = lane.step({arrow, spectral, spear, spent, rocket});
            const auto& bodies = initial.level(level).entities;
            require(bodies.size() == 5, "the four kinds appear in the command dimension");
            const auto born = [&](std::size_t i) {
                const auto entity = lane.strict->appearance(level, bodies.at(i).id);
                require(entity && entity == lane.oracle->appearance(level, bodies.at(i).id) && own_stream(*entity) &&
                        std::ranges::equal(entity->projectile_tags().values(), arrow.projectile->tags),
                        "ownerless birth retains tags and a private stream");
                return entity.value();
            };
            const auto made = born(0);
            const auto& shot = *made.arrow().shot;
            require(shot.ownerless && !shot.launched && shot.left_owner && shot.critical && !shot.pickup_disabled &&
                    !shot.creative_only && shot.weapon == a.weapon && made.arrow_damage() == a.damage &&
                    shot.extinguished == (v == 769), "unlaunched arrow with explicit departure");
            require(born(1).arrow().spectral_duration == 100 && born(1).arrow_damage() == 4.75 &&
                    born(1).arrow().fire == 3 && born(1).arrow().shot->creative_only, "custom spectral flight");
            require(born(2).trident().ownerless && born(2).trident().projectile == spear.projectile->item &&
                    !born(2).trident().dealt_damage && born(3).trident().dealt_damage,
                    "wear and spent state are independent");
            const auto launch = born(4).rocket();
            require(launch.angled && launch.owner == PlayerKey{} && launch.life == 7 && launch.lifetime == 31 &&
                    launch.projectile == rocket.projectile->item && !launch.flight(v).launched,
                    "an elapsed fuse does not imply a prior launch");
            const auto next = lane.step();
            lane.open(initial);
            require(lane.step() == next, "reloading preserves clocks and launch provenance");
            const auto& moved = next.level(level).entities;
            require(moved.size() == 5 && moved[0].arrow().shot->launched && !moved[0].arrow().shot->extinguished &&
                    moved[1].arrow().fire < 3 && moved[2].trident().launched && moved[2].trident().left_owner &&
                    moved[2].trident().fire == (v == 769 ? -1 : 0) &&
                    moved[4].rocket().life > 7 && moved[4].rocket().flight(v).launched &&
                    moved[4].rocket().flight(v).fire == (v == 769 ? -1 : 0) && !moved[4].rocket().launch,
                    "dry flight restores the release's normal fire and launcher state");
        }
    }
}

CIRCUIT_TEST("uncollectable summon stacks cannot enter an inventory or multiply projectile effects") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Launch bad(game, DimensionId::overworld);
        Launch clean(game, DimensionId::overworld);
        const auto v = bad.bundle.protocol;
        auto arrow = flight("arrow", v, 3);
        arrow.projectile->item.count = 99;
        arrow.projectile->flight->pickup = 1;
        auto spear = flight("trident", v, 6);
        spear.projectile->item.count = 3;
        spear.projectile->flight->pickup = 1;
        auto weapon = flight("arrow", v, 9);
        weapon.projectile->flight->weapon = {items::stone, 1};
        auto illegal = flight("spectral_arrow", v, 12);
        illegal.projectile->item.item = items::arrow;
        require(bad.step({arrow, spear, weapon, illegal}) == clean.step() &&
                std::ranges::count(bad.strict->events(), TraceKind::command_rejected, &TraceRecord::kind) == 4,
                "validation precedes all draws, allocations and side effects");
        arrow.projectile->flight->pickup = 0;
        spear.projectile->flight->pickup = 2;
        const auto state = bad.step({arrow, spear});
        const auto& list = state.overworld().entities;
        require(list.size() == 2 && list.at(0).arrow().shot->pickup_disabled &&
                list.at(0).arrow().shot->effect_item() == ItemStack{items::arrow, 1} &&
                list.at(0).arrow().shot->projectile == arrow.projectile->item &&
                list.at(1).trident().pickup == 2 && list.at(1).trident().projectile == spear.projectile->item,
                "only irreversible pickup modes keep counts above the inventory limit");
        clean.open(state);
        require(clean.step() == bad.step(), "uncollectable stacks remain unrecoverable after reloading");
        auto blank = flight("firework_rocket", v, 13);
        const auto started = bad.step({blank});
        const auto after = bad.step();
        require(started.next_entity_id == state.next_entity_id + 1 && after.overworld().entities.size() == 2,
                "a zero-fuse summon expires on its first turn");
    }
}
} // namespace
