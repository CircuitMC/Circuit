// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/contracts/cauldron_contact.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/living.hpp>
#include <algorithm>
#include <circuit/runtime/strict.hpp>
#include <array>
#include <cmath>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
constexpr PlayerKey owner{33, 77};
constexpr BlockPos target{8, 64, 2};
constexpr Vec3 feet{8.5, 64.25, 2.5};
constexpr auto surface = DimensionId::overworld;

struct Cauldron {
    const VersionBundle& bundle;
    DimensionId level;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;

    explicit Cauldron(std::string_view version, DimensionId host = surface, std::string_view rules = portal_rules)
        : bundle(**BundleRegistry::select_for_replay(version, rules)), level(host) {
        WorldDump state;
        state.entity_namespace = circuit::entity::Uuid{41, 67};
        state.next_entity_id = 1;
        open(state);
        step({ticket(7, {}, 0)});
        step({place({8, 63, 2}, blocks::stone()), place({9, 63, 2}, blocks::stone()),
              PlayerPresence{owner, feet}, PlayerMode{owner, 0}});
    }
    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 41, {}, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, {}, &state);
        require(strict->dump() == oracle->dump(), "both engines recover the same station");
    }
    WorldDump step(std::vector<CommandBody> commands) {
        const auto actions = admit(std::move(commands), [&](std::size_t) { return level; });
        strict->advance(actions);
        oracle->advance(actions);
        const auto result = strict->dump();
        const auto other = oracle->dump();
        require(result == other && digest(result) == digest(other), "same vessel state and digest");
        require(strict->trace() == oracle->trace() && strict->events() == oracle->events() &&
                strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(),
                "same ordered vessel use and dirty columns");
        return result;
    }
    BlockState state(std::string_view name, int fill = 0) const {
        const auto block = registry::find_block(bundle.schema.content_release, name).value();
        const std::array props{registry::Property{"level", std::to_string(fill)}};
        return BlockState::registered(fill ? registry::state_of(block, props).value() : registry::block(block).default_state);
    }
    WorldDump player(Vec3 origin, BlockState pot, int fire = 101, std::uint8_t mode = 0,
                     std::vector<CommandBody> extra = {}) {
        auto save = strict->dump();
        auto& body = *save.players.at(0).avatar;
        body.living.fire_ticks = fire;
        body.living.health = 20;
        body.living.hurt_cooldown = 0;
        open(save);
        std::vector<CommandBody> setup{PlayerPresence{owner, origin}, PlayerMode{owner, mode, mode == 2}, place(target, pot)};
        setup.insert(setup.end(), extra.begin(), extra.end());
        return step(std::move(setup));
    }
    void check(cauldron_event::Action expected = {}) const {
        const auto events = of_kind(strict->events(), TraceKind::cauldron_contact);
        if (expected == cauldron_event::Action{}) {
            require(events.empty(), "no cauldron receipt");
            return;
        }
        require(events.size() == 1 && events[0].dimension == level && cauldron_event::action(events[0]) == expected &&
                events[0].a == owner.hi && events[0].b == owner.lo, "one contact for the correct body");
    }
};

CIRCUIT_TEST("cauldron contact checks the feet against the liquid surface and the versioned wall shape") {
    using enum cauldron_event::Action;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Cauldron c(version);
        for (auto fluid : {"water_cauldron", "powder_snow_cauldron"}) {
            for (int level : {1, 2, 3}) {
                const auto pot = c.state(fluid, level);
                const auto surface_y = target.y + (6 + 3 * level) / 16.;
                const auto above = c.player({feet.x, surface_y, feet.z}, pot);
                c.check();
                require(state_at(above, target) == pot && above.players[0].avatar->living.fire_ticks == 100, "equality is dry");
                const auto wet = c.player({feet.x, surface_y - .00001, feet.z}, pot);
                c.check(player_extinguished);
                const auto next = level == 1 ? c.state("cauldron") : c.state("water_cauldron", level - 1);
                require(state_at(wet, target) == next && wet.players[0].avatar->living.fire_ticks <= 0,
                        "one layer quenches a burning player and melts the remaining snow");
                c.open(wet);
                const auto repeat = c.step({PlayerPresence{owner, feet}});
                c.check();
                require(state_at(repeat, target) == next, "a recovered player cannot spend another layer while cold");
            }
        }
        const auto shallow = c.state("water_cauldron", 1);
        const bool modern = c.bundle.protocol == 772;
        c.player({8.42501, 64.985, 2.5}, shallow);
        c.check();
        c.player({8.425, 64.985, 2.5}, shallow);
        c.check(modern ? player_extinguished : cauldron_event::Action{});
        c.player({8.425, 64.99999, 2.5}, shallow);
        c.check(modern ? player_extinguished : cauldron_event::Action{});
        c.player({8.425, 64.999991, 2.5}, shallow);
        c.check();
        c.player({8.5, 62.4, 2.5}, shallow);
        c.check(modern ? player_extinguished : cauldron_event::Action{});
        c.player({8.5, 62.45001, 2.5}, shallow);
        c.check(player_extinguished);
        c.player(feet, shallow, 1);
        c.check();
        c.player(feet, shallow, 101, 3);
        c.check();
        for (std::uint8_t mode : {1, 2}) {
            c.player(feet, shallow, 101, mode);
            c.check(player_extinguished);
        }
    }
}

CIRCUIT_TEST("cauldron contact in lava keeps ordinary fire pulses and honors fireDamage in all levels") {
    using enum cauldron_event::Action;
    for (auto version : {"java-1.21.4", "java-1.21.8"})
        for (auto world : {surface, DimensionId::the_nether, DimensionId::the_end}) {
            Cauldron c(version, world);
            const auto lava = c.state("lava_cauldron");
            const auto hit = c.player(feet, lava, -20);
            c.check(player_lava);
            const auto events = of_kind(c.strict->events(), TraceKind::player_hurt);
            require(events.size() == 1 && (events[0].c & 255) == static_cast<unsigned>(Harm::lava) &&
                    events[0].dimension == world && state_at(hit, target, world) == lava &&
                    hit.players.at(0).avatar->living.health == 16.f && hit.players.at(0).avatar->living.fire_ticks == 300,
                    "one fresh four-point hit without depletion");
            c.open(hit);
            const auto stay = c.step({PlayerPresence{owner, feet}});
            require(stay.players.at(0).avatar->living.health == 16.f && stay.players.at(0).avatar->living.fire_ticks == 300,
                    "the hurt window survives a restart");
            const auto rinse = c.step({place(target, c.state("powder_snow_cauldron", 3))});
            c.check(player_extinguished);
            require(state_at(rinse, target, world) == c.state("water_cauldron", 2) &&
                    rinse.players.at(0).avatar->living.fire_ticks <= 0, "the correct world spends one layer");
            const auto safe = c.player(feet, lava, -20, 0, {SetGameRule{"fireDamage", 0}});
            c.check();
            require(safe.players.at(0).avatar->living.fire_ticks == 300 && safe.players.at(0).avatar->living.health == 20.f,
                    "fireDamage suppresses injury while preserving ignition");
            const auto creative = c.player(feet, lava, -20, 1);
            require(creative.players.at(0).avatar->living.health == 20.f &&
                    creative.players.at(0).avatar->living.fire_ticks == 1, "creative ignition is limited to one tick");
        }
}

CIRCUIT_TEST("cauldron contact after a fire pulse applies only the difference and preserves the lethal cause") {
    using enum cauldron_event::Action;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Cauldron c(version);
        const auto initial = c.strict->dump();
        const auto lava = c.state("lava_cauldron");
        for (float health : {20.f, 4.f, 1.f}) {
            auto state = initial;
            auto& living = state.players.at(0).avatar->living;
            living.health = health;
            living.fire_ticks = 100;
            c.open(state);
            const auto result = c.step({PlayerPresence{owner, feet}, place(target, lava)});
            const auto& life = result.players.at(0).avatar->living;
            const auto hits = of_kind(c.strict->events(), TraceKind::player_hurt);
            const bool first_kill = health == 1.f;
            require(life.health == std::max(0.f, health - 4.f) && life.dead == (health <= 4.f) &&
                    hits.size() == (first_kill ? 1u : 2u), "a four-point total and one fatal event at most");
            require((hits.front().c & 255) == static_cast<unsigned>(Harm::on_fire) &&
                    (hits.front().c & hurt_event::fresh) && bool(hits.front().c & hurt_event::killed) == first_kill,
                    "periodic fire owns the hurt animation");
            if (!first_kill)
                require((hits.back().c & 255) == static_cast<unsigned>(Harm::lava) &&
                        !(hits.back().c & hurt_event::fresh) && bool(hits.back().c & hurt_event::killed) == life.dead,
                        "lava owns only the stronger damage and its own death");
            c.check(first_kill ? cauldron_event::Action{} : player_lava);
        }
    }
}

CIRCUIT_TEST("cauldron contact tests a rising player's accepted move when the batch fills the basin") {
    using enum cauldron_event::Action;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (double end : {.48, .6, .98, .99999, .999991, 1.0}) {
        Cauldron c(version);
        const auto empty = c.state("cauldron");
        const std::uint16_t key = c.bundle.protocol == 769 ? 41 : 42;
        std::vector<std::byte> contents(5);
        contents[0] = std::byte{1};
        const auto water = ItemStack{items::potion, 1, 0, ComponentPatch::make(c.bundle.protocol, {{key, contents}}, {}, {})};
        const auto change = c.player({feet.x, 64.48, feet.z}, empty, 101, 0, {
            SetPlayerSlot{owner, 36, water}, PlayerMove{owner, {feet.x, 64 + end, feet.z}, 0, 0, false},
            PlayerUse{owner, 36, target, Direction::up, Direction::south, Direction::south, false, true, 3, 3}});
        require(change.players.at(0).avatar->position.y == 64 + end && change.players.at(0).slots[36].item == items::glass_bottle,
                "movement and fill both accepted");
        const bool wet = end < .5625 || (end <= .99999 && c.bundle.protocol == 772);
        c.check(wet ? player_extinguished : cauldron_event::Action{});
        require(state_at(change, target) == (wet ? empty : c.state("water_cauldron", 1)), "the final cell limits the sweep");
    }
}

CIRCUIT_TEST("cauldron contact distinguishes moving item heat, a lethal pulse and the final lava sound") {
    using enum cauldron_event::Action;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Cauldron c(version);
        auto initial = c.step({PlayerPresence{owner, {9.5, 64, 2.5}},
                               SpawnItem{{8.5, 64.48, 2.5}, {}, {items::stone, 1}, 32767, 0, true, true}});
        require(initial.overworld().entities.size() == 1, "one ordinary item");
        const auto run = [&](BlockState block, int health, int fire, double rise = 0., bool immune = false) {
            auto before = initial;
            auto& item = before.level(surface).entities.at(0);
            item.item().health = health;
            item.item().fire = fire;
            item.velocity.y = rise;
            if (immune) item.item().stack.item = items::by_name("minecraft:netherite_ingot").value();
            c.open(before);
            return c.step({place(target, block)});
        };
        const auto lava = c.state("lava_cauldron");
        const auto first = run(lava, 5, 101);
        const auto& live = first.overworld().entities.at(0);
        c.check();
        require(live.item().health == 1 && live.item().fire == 300 && live.velocity == Vec3{}, "no lava buoyancy");
        c.open(first);
        require(c.step({}).overworld().entities.empty(), "a due fire pulse costs the last hit point");
        c.check();
        require(run(lava, 5, 100).overworld().entities.empty(), "a prior pulse leaves four hit points");
        const auto gone = of_kind(c.strict->events(), TraceKind::entity_removed);
        const auto burn = of_kind(c.strict->events(), TraceKind::cauldron_contact);
        require(gone.size() == 1 && burn.size() == 1 && burn[0].a == gone[0].a && burn[0].b == 0 &&
                cauldron_event::action(burn[0]) == item_destroyed && burn[0].key.seq > gone[0].key.seq,
                "the ambient sound belongs only to a lethal lava contact");
        const auto immune = run(lava, 5, 0, 0., true);
        require(immune.overworld().entities.at(0).item().health == 5 &&
                immune.overworld().entities.at(0).item().fire <= 0, "fireproof items keep their health");
        const auto shallow = c.state("powder_snow_cauldron", 1);
        for (double rise : {0., .125, .5, .625}) {
            const auto after = run(shallow, 5, 101, rise);
            const bool wet = !rise || (rise < .52 && c.bundle.protocol == 772);
            require((after.overworld().entities.at(0).item().fire <= 0) == wet &&
                    state_at(after, target) == (wet ? c.state("cauldron") : shallow),
                    "only the newer server checks the path through the remaining liquid");
        }
    }
}

} // namespace
