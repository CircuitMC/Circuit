// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"
#include <circuit/contracts/conduit_event.hpp>
#include <circuit/gameplay/plain_placement.hpp>
#include <circuit/gameplay/living.hpp>

namespace {
using namespace circuit::test;
using conduit_event::Action;

constexpr BlockPos center{7, 64, 7};
constexpr PlayerKey owner{6, 70};
constexpr auto games = {"java-1.21.4", "java-1.21.8"};

struct Tank : dispenser::Rack {
    explicit Tank(const char* game) : Rack(game, DimensionId::overworld) {
        auto saved = strict->dump();
        saved.time = 39;
        open(saved);
    }

    conduit::State state() const {
        const auto box = strict->block_entity(level, center);
        require(box && *box && (*box)->conduit, "live conduit");
        return *(*box)->conduit;
    }
    BlockState block(std::string_view name) const {
        const auto id = registry::find_block(bundle.schema.content_release, name).value();
        return BlockState::registered(registry::block(id).default_state);
    }
    auto records(TraceKind kind) const { return of_kind(strict->events(), kind); }
    std::vector<Action> sounds() const {
        std::vector<Action> actions;
        for (const auto& event : records(TraceKind::conduit_sound)) {
            require(conduit_event::sound(event), "sound origin");
            actions.push_back(conduit_event::action(event));
        }
        return actions;
    }
    std::vector<CommandBody> frame(unsigned size) const {
        const BlockState pieces[]{block("prismarine"), block("prismarine_bricks"),
                                  block("dark_prismarine"), block("sea_lantern")};
        std::vector<CommandBody> out;
        unsigned n = 0;
        for (int y = -2; y <= 2; ++y) for (int x = -2; x <= 2; ++x) for (int z = -2; z <= 2; ++z) {
            BlockPos at{center.x + x, center.y + y, center.z + z};
            const auto radius = std::max({std::abs(x), std::abs(y), std::abs(z)});
            BlockState value = blocks::glass();
            if (!radius) value = block("conduit");
            else if (radius == 1) value = blocks::water_source();
            else if (!x || !y || !z) {
                if (n < size) value = pieces[n % 4];
                ++n;
            }
            out.emplace_back(place(at, value));
        }
        require(n == 42, "three complete rings");
        return out;
    }
    void before_pulse() {
        while ((strict->time() + 1) % 40) step();
    }
};

CIRCUIT_TEST("conduit placement snapshots the current fluid and never spends twice") {
    const auto base = center.relative(Direction::down);
    for (auto version : games) for (auto prior : {blocks::air(), blocks::water_flowing(7),
                                                 blocks::water_source(), blocks::water_falling()}) {
        Tank rack(version);
        PlayerUse use{owner, hotbar_first, base, Direction::up, Direction::east, Direction::east, false, true, 3, 3};
        use.place_item = items::conduit;
        rack.step({PlayerPresence{owner, {4.5, 64, 7.5}}, PlayerMode{owner, 0},
                   place(base, blocks::stone()), place(center, prior),
                   SetPlayerSlot{owner, hotbar_first, {items::conduit, 2}}, use, use});
        const auto cue = rack.records(TraceKind::conduit_place);
        const auto raw = rack.strict->block(rack.level, center).value();
        const bool wet = prior == blocks::water_source() || prior == blocks::water_falling();
        require(cue.size() == 1 && cue[0].a == raw.raw() && PlayerKey{cue[0].b, cue[0].c} == owner &&
                conduit::block(raw) && waterlogged_block(raw) == wet &&
                rack.strict->player(owner)->slots[hotbar_first] == ItemStack{items::conduit, 1} &&
                !rack.state().active, "falling water and source both start wet");
        rack.step({SetPlayerSlot{owner, hotbar_first, {items::netherite_pickaxe, 1}}, PlayerBreak{owner, center, true}});
        const auto drops = rack.records(TraceKind::entity_spawned);
        const auto left = rack.strict->block(rack.level, center).value();
        require(left == (wet ? blocks::water_source() : blocks::air()) && drops.size() == 1,
                "a mined conduit leaves only the water it contained");
        const auto item = rack.strict->appearance(rack.level, {drops[0].a});
        require(item && item->kind == EntityKind::item && item->item().stack == ItemStack{items::conduit, 1},
                "single core drop without a copied target");
    }
}

CIRCUIT_TEST("a 16-block frame grants wet players 260 ticks and loses activation with one obstructed cell") {
    for (auto version : games) for (unsigned count : {15, 16}) {
        Tank rack(version);
        auto edits = rack.frame(count);
        edits.insert(edits.end(), {place({2,63,7}, blocks::stone()), place({2,64,7}, blocks::water_source()),
                                   PlayerPresence{owner, {2.5,64,7.5}}, PlayerMode{owner, 0}});
        const auto saved = rack.step(std::move(edits));
        const auto grants = rack.records(TraceKind::conduit_power);
        if (count == 15) {
            require(!rack.state().active && grants.empty() && rack.sounds().empty(), "incomplete frame");
            continue;
        }
        require(grants.size() == 1 && PlayerKey{grants[0].a, grants[0].b} == owner, "only the wet player");
        const splash_effect::level top{grants[0].c};
        require(top.id() == effects::id("conduit_power") && top.amplifier() == 0 && top.duration() == 260 &&
                top.ambient() && top.particles() && top.icon() && top.added(), "conduit power flags");
        const auto core = rack.state();
        require(core.active && core.short_after >= 100 && core.short_after <= 139 &&
                rack.sounds() == std::vector{Action::activate, Action::short_ambient}, "activation and first sound");
        rack.open(saved);
        rack.before_pulse();
        rack.step({place(center.relative(Direction::east), blocks::glass())});
        require(rack.sounds() == std::vector{Action::deactivate} && !rack.state().active &&
                rack.state().short_after == core.short_after, "deactivation preserves ambient timing");
    }
}

CIRCUIT_TEST("conduits acquire wet hostiles by box and check an existing lock by cell distance") {
    for (auto version : games) for (bool diagonal : {false, true}) {
        Tank rack(version);
        SpawnZombie fixed;
        fixed.position = {14.5, 64, diagonal ? 14.5 : 7.5};
        fixed.persistent = fixed.no_ai = fixed.no_gravity = true;
        const auto feet = block_of(fixed.position);
        auto edits = rack.frame(42);
        edits.insert(edits.end(), {SetDifficulty{2}, SetDayTime{18000}, place(feet.relative(Direction::down), blocks::stone()),
                                   place(feet, blocks::water_source()), fixed});
        const auto saved = rack.step(std::move(edits));
        const auto& victim = saved.overworld().entities.at(0);
        require(victim.zombie().health == 16 && rack.state().target == victim.uuid &&
                rack.records(TraceKind::conduit_target).size() == 1, "wet diagonal target can be acquired");
        const auto& events = rack.strict->events();
        const auto wound = std::ranges::find(events, TraceKind::animal_magic_hurt, &TraceRecord::kind);
        require(wound != events.end() && wound - events.begin() >= 2 &&
                conduit_event::strike(wound[-2], wound[-1], *wound), "magic wound follows the victim sound");
        rack.open(saved);
        rack.before_pulse();
        const auto resumed = rack.step({place(feet, blocks::air())});
        const auto changed = rack.records(TraceKind::conduit_target);
        require(resumed.overworld().entities.at(0).zombie().health == (diagonal ? 16 : 12) &&
                rack.state().target.has_value() == !diagonal, "a nearby lock survives drying but a diagonal one expires");
        require(diagonal ? (changed.size() == 1 && !changed.front().c) : changed.empty(),
                "target data only on change");
        require(rack.sounds() == (diagonal ? std::vector{Action::ambient} :
                                std::vector{Action::attack, Action::ambient}), "80-tick ambient order");
    }
}
} // namespace
