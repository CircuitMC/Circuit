// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"
#include <circuit/gameplay/vibration.hpp>

namespace {
using namespace circuit::test;
constexpr PlayerKey actor{32, 1}, companion{32, 2}, watcher{32, 3};
constexpr BlockPos alarm{11, 64, 6};
constexpr Vec3 on_top{11.5, 64.5, 6.5}, away{4.5, 64., 4.5};

struct Alarm : dispenser::Rack {
    explicit Alarm(const char* game, bool natural = true) : Rack(game, DimensionId::overworld) {
        step({SetDifficulty{2}, SetGameRule{"doMobSpawning", 0}, place({4, 63, 4}, blocks::stone()),
              place(alarm, block("sculk_shrieker", natural)),
              PlayerPresence{actor, away}, PlayerMode{actor, 0}});
    }
    BlockState block(std::string_view name, bool natural = false) const {
        const auto id = registry::find_block(bundle.schema.content_release, name).value();
        auto props = registry::properties(registry::block(id).default_state);
        for (auto& [key, value] : props) if (key == "can_summon") value = natural ? "true" : "false";
        return BlockState::registered(registry::state_of(id, props).value());
    }
    vibration::Shrieker data() const {
        const auto be = strict->block_entity(level, alarm);
        require(be && *be && (*be)->shrieker, "shrieker present");
        return *(*be)->shrieker;
    }
    bool ringing() const {
        const auto state = strict->block(level, alarm).value();
        for (const auto& [key, val] : registry::properties(state.registry_state()))
            if (key == "shrieking") return val == "true";
        return false;
    }
    auto records(TraceKind kind) const { return of_kind(strict->events(), kind); }
    void heard(bool wanted) const {
        const auto events = records(TraceKind::level_event);
        require(std::ranges::count_if(events, [](const auto& e) {
            return e.a == 3007 && !e.b && !e.c && e.pos == alarm;
        }) == (wanted ? 1 : 0), "exactly one shriek per activation");
    }
};

CIRCUIT_TEST("shriek ends after ninety world turns, warns eligible companions and excludes creative from darkness") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Alarm rig(game);
        auto setup = rig.step({PlayerPresence{companion, {5.5, 64., 6.5}}, PlayerMode{companion, 1},
                               PlayerPresence{watcher, {5.5, 64., 8.5}, true}});
        for (auto& p : setup.players) if (p.player == companion) p.profile.warning_level = 1;
        rig.open(setup);
        rig.step({PlayerPresence{actor, on_top}});
        rig.heard(true);
        require(rig.ringing() && rig.data().warning == 2 &&
                rig.strict->player(actor)->profile.warning_level == 2 &&
                rig.strict->player(companion)->profile.warning_level == 2 &&
                !rig.strict->player(watcher)->profile.warning_level, "highest level plus one");
        rig.open(rig.step({PlayerPresence{actor, away}}));
        for (int n = 2; n < 90; ++n) rig.step();
        require(rig.ringing() && rig.records(TraceKind::shrieker_warning).empty(), "not early");
        rig.step();
        const auto warnings = rig.records(TraceKind::shrieker_warning);
        const auto effects = rig.records(TraceKind::player_darkness);
        require(!rig.ringing() && warnings.size() == 1 && warnings.front().a == 2 &&
                effects.size() == 1 && effects.front().a == actor.hi && effects.front().b == actor.lo &&
                splash_effect::level{effects.front().c}.duration() == 260, "survival player only");
        rig.step({PlayerPresence{actor, on_top}});
        rig.heard(false);
        require(!rig.ringing() && rig.strict->player(actor)->profile.warning_cooldown, "shared cooldown");
    }
}

CIRCUIT_TEST("shrieker travel carries a button user through a sensor and a save at each stage") {
    constexpr BlockPos switch_at{4, 64, 6}, sensor{7, 64, 6};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool button : {false, true}) {
        Alarm rig(game);
        rig.step({place({4, 63, 6}, blocks::stone()),
                  place(switch_at, button ? blocks::button(blocks::ButtonKind::stone, false,
                                                           Direction::north, blocks::LeverFace::floor)
                                          : blocks::lever()),
                  place(sensor, rig.block("sculk_sensor"))});
        rig.step({PlayerUse{actor, hotbar_first, switch_at, Direction::up, Direction::south,
                            Direction::south, false, true, 3, 3}});
        rig.step();
        rig.step();
        require(rig.records(TraceKind::sensor_click).size() == 1, "both pulses activate the sensor");
        if (!button) {
            require(!rig.data().pending, "a source-free lever cannot alert a shrieker");
            continue;
        }
        const auto selected = rig.data().pending;
        require(selected && !selected->delay && selected->signal.event == vibration::Event::tendrils,
                "selected in activation turn");
        rig.open(rig.strict->dump());
        rig.step();
        const auto beam = rig.records(TraceKind::vibration_travel);
        require(beam.size() == 1 && beam[0].pos == alarm && beam[0].b == 4 && !beam[0].c &&
                rig.data().pending && rig.data().pending->delay == 3, "second wave starts on following turn");
        rig.open(rig.strict->dump());
        rig.step();
        rig.step();
        require(!rig.ringing() && rig.records(TraceKind::vibration_travel).empty(), "no duplicate wave");
        rig.step();
        rig.heard(true);
        require(!rig.data().pending && rig.data().warning == 1, "button source warned");
    }
}

CIRCUIT_TEST("ordinary or disabled shriekers retain the earliest already scheduled block tick") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (int mode : {0, 1, 2}) {
        Alarm rig(game, mode != 0);
        if (mode == 1) rig.step({SetGameRule{"doWardenSpawning", 0}});
        if (mode == 2) rig.step({SetDifficulty{0}});
        rig.step({PlayerPresence{actor, on_top}});
        rig.heard(true);
        require(!rig.data().warning && !rig.strict->player(actor)->profile.warning_level, "visual only");
        rig.step({PlayerPresence{actor, away}, place(alarm, blocks::stone())});
        rig.step({place(alarm, rig.block("sculk_shrieker")), PlayerPresence{actor, on_top}});
        rig.heard(true);
        rig.step({PlayerPresence{actor, away}});
        for (int n = 4; n < 90; ++n) rig.step();
        require(rig.ringing(), "still waiting");
        rig.step();
        require(!rig.ringing() && rig.records(TraceKind::shrieker_warning).empty() &&
                rig.records(TraceKind::player_darkness).empty(), "old scheduled tick ends the second shriek");
    }
}

CIRCUIT_TEST("player warning progress advances after an active turn and expires on the turn after 12000") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Alarm rig(game);
        auto state = rig.strict->dump();
        auto& profile = state.players.front().profile;
        profile.warning_ticks = 11999;
        profile.warning_level = 2;
        profile.warning_cooldown = 1;
        rig.open(state);
        rig.step();
        require(rig.strict->player(actor)->profile.warning_ticks == 12000 &&
                rig.strict->player(actor)->profile.warning_level == 2 &&
                !rig.strict->player(actor)->profile.warning_cooldown, "last full turn");
        rig.open(rig.step({PlayerPresence{actor, {}, false, false}}));
        rig.step();
        require(rig.strict->player(actor)->profile.warning_ticks == 12000, "offline clock stopped");
        rig.step({PlayerPresence{actor, away}});
        require(!rig.strict->player(actor)->profile.warning_ticks &&
                rig.strict->player(actor)->profile.warning_level == 1, "one level decays on return");
    }
}

CIRCUIT_TEST("a fourth warning selects standing clearance before creating the emerging warden") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool blocked : {false, true}) {
        Alarm rig(game);
        std::vector<CommandBody> floor{ticket(24, {1, 0}, 0)};
        for (int x = alarm.x - 5; x <= alarm.x + 5; ++x) for (int z = alarm.z - 5; z <= alarm.z + 5; ++z) {
            floor.push_back(place({x, 63, z}, blocks::stone()));
            if (blocked) {
                // Two blocks of headroom are enough for a buried body.
                // The spawn check must use the full standing height.
                for (int y : {66, 69, 70}) floor.push_back(place({x, y, z}, blocks::stone()));
            }
        }
        auto state = rig.step(std::move(floor));
        state.players.front().profile.warning_level = 3;
        rig.open(state);
        rig.step({PlayerPresence{actor, on_top}});
        require(rig.data().warning == 4, "final warning starts");
        rig.step({PlayerPresence{actor, away}});
        for (int n = 2; n < 90; ++n) rig.step();
        const auto response = rig.step();
        const auto& bodies = response.level(rig.level).entities;
        const auto warnings = rig.records(TraceKind::shrieker_warning);
        require(rig.records(TraceKind::player_darkness).size() == 1, "darkness survives either outcome");
        if (blocked) {
            require(bodies.empty() && warnings.size() == 1 && warnings.front().a == 4, "no standing clearance");
            continue;
        }
        require(bodies.size() == 1 && warnings.empty(), "successful spawn replaces the warning");
        const auto& body = bodies.front();
        require(body.kind == EntityKind::warden && body.seeded && body.uuid != circuit::entity::Uuid{} &&
                body.mob().health == 500.f && body.position.y == 64. &&
                body.mob().warden.read().action == WardenAction::emerge, "initialized after the position search");
        const auto calls = rig.records(TraceKind::warden_sound);
        require(!calls.empty() && calls.front().a == std::to_underlying(WardenSound::agitated),
                "shrieker response precedes the warden's first sound");
        const auto left = body.mob().warden.read().action_ticks;
        rig.open(response);
        const auto resumed = rig.step();
        const auto& child = resumed.level(rig.level).entities.front();
        require(child.uuid == body.uuid && child.mob().warden.read().action_ticks + 1 == left,
                "the saved emergence does not start a second time");
    }
}
} // namespace
