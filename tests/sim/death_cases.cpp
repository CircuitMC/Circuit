// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/living.hpp>
#include <circuit/contracts/wildlife.hpp>
#include <circuit/runtime/strict.hpp>

// What stays and what falls when a player dies, recorded on both official
// servers (death).
namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;
constexpr PlayerKey player{33, 77};

struct Grave {
    const VersionBundle& bundle;
    Admissions admit;
    std::unique_ptr<runtime::Engine> strict, oracle;

    Grave(const char* game, std::uint8_t mode) : bundle(**BundleRegistry::select_for_replay(game, portal_rules)) {
        WorldDump initial;
        initial.entity_namespace = circuit::entity::Uuid{3, 9};
        initial.next_entity_id = 1;
        open(initial);
        step({ticket(1, {}, 1), place({4, 63, 4}, blocks::stone()), PlayerPresence{player, {4.5, 64, 4.5}},
              PlayerMode{player, mode, mode == 2}});
        std::vector<CommandBody> dress;
        const std::pair<std::uint8_t, std::uint16_t> slots[]{{hotbar_first, items::stone}, {9, items::apple}, {8, items::iron_boots},
            {7, items::iron_leggings}, {6, items::iron_chestplate}, {5, items::iron_helmet}, {offhand_slot, items::egg}};
        for (const auto& [slot, item] : slots) dress.push_back(SetPlayerSlot{player, slot, {item, 1}});
        dress.push_back(ChangeExperience{player, 3, true});
        step(std::move(dress));
    }
    void open(const WorldDump& state) {
        strict = runtime::strict_engine_factory()(bundle, 7, {}, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, {}, &state);
    }
    WorldDump step(std::vector<CommandBody> bodies = {}) {
        const auto commands = admit(std::move(bodies));
        strict->advance(commands);
        oracle->advance(commands);
        auto state = strict->dump();
        require(first_difference(state, oracle->dump()).empty() && strict->trace() == oracle->trace(), "both engines agree");
        return state;
    }
    std::vector<std::uint16_t> fallen(const WorldDump& state) const {
        std::vector<std::uint16_t> out;
        for (const auto& e : state.level(DimensionId::overworld).entities)
            if (e.kind == EntityKind::item) out.push_back(e.item().stack.item);
        return out;
    }
};

CIRCUIT_TEST("a dead player's off hand falls before the armor since 1.21.8") {
    using namespace items;
    for (const auto* game : {"java-1.21.4", "java-1.21.8"})
        for (const std::uint8_t mode : {0, 1}) {
            Grave g(game, mode);
            const auto state = g.step({PlayerHurt{player, 1000, static_cast<std::uint8_t>(Harm::kill)}});
            const std::vector<std::uint16_t> older{stone, apple, iron_boots, iron_leggings, iron_chestplate, iron_helmet, egg},
                newer{stone, apple, egg, iron_boots, iron_leggings, iron_chestplate, iron_helmet};
            require(state.players.at(0).avatar->living.dead && g.fallen(state) == (g.bundle.protocol == 772 ? newer : older), "order");
            require(state.players.at(0).xp_level == 0, "the experience falls too");
        }
}

CIRCUIT_TEST("a dead spectator keeps items and experience") {
    for (const auto* game : {"java-1.21.4", "java-1.21.8"}) {
        Grave g(game, 3);
        const auto state = g.step({PlayerHurt{player, 1000, static_cast<std::uint8_t>(Harm::kill)}});
        const auto& body = state.players.at(0);
        require(body.avatar->living.dead && state.level(DimensionId::overworld).entities.empty(), "nothing falls");
        require(body.xp_level == 3 && body.slots[offhand_slot].item == items::egg, "and everything stays");
    }
}

// Six kinds were seen on both official servers, 60 ticks after the death.
CIRCUIT_TEST("creatures forgive a dead player unless the rule forbids it") {
    namespace wild = circuit::contracts::wildlife;
    const auto grudge = [](const Entity& e) {
        if (e.kind == EntityKind::zombified_piglin) return e.piglin().angry_at;
        if (e.kind == EntityKind::wolf) return wild::as<wild::Wolf>(e.mob().equipped().profile).angry_at;
        if (e.kind == EntityKind::bee) return wild::as<wild::Bee>(e.mob().equipped().profile).angry_at;
        if (e.kind == EntityKind::polar_bear) return wild::as<wild::PolarBear>(e.mob().equipped().profile).angry_at;
        return e.mob().angry_at;
    };
    for (const auto* game : {"java-1.21.4", "java-1.21.8"})
        for (const bool forgiving : {true, false})
            for (const auto kind : {EntityKind::zombified_piglin, EntityKind::enderman, EntityKind::iron_golem, EntityKind::wolf,
                                    EntityKind::bee, EntityKind::polar_bear}) {
                Grave g(game, 0);
                g.step({SetGameRule{"forgiveDeadPlayers", forgiving}, SetGameRule{"keepInventory", 1}, place({12, 63, 12}, blocks::stone())});
                const Vec3 stand{12.5, 64, 12.5};
                if (kind == EntityKind::zombified_piglin) g.step({SpawnZombie{.position = stand, .zombified_piglin = true}});
                auto state = g.strict->dump();
                auto& bodies = state.level(DimensionId::overworld).entities;
                if (kind != EntityKind::zombified_piglin) {
                    auto& e = bodies.emplace_back(kind);
                    e.position = stand;
                    e.assign_spawn_id({state.next_entity_id++});
                    e.uuid = {21, e.id.value};
                    e.seeded = true;
                    e.own_random = LevelRandom(4411).state();
                    e.mob().persistent = true;
                }
                require(bodies.size() == 1 && bodies.front().kind == kind, std::to_string(bodies.size()) + " bodies for " + std::string(entity_kind_name(kind)) +
                        (bodies.empty() ? "" : ", first " + std::string(entity_kind_name(bodies.front().kind))));
                auto& e = bodies.front();
                if (e.kind == EntityKind::zombified_piglin) e.piglin() = {.angry_at = player, .anger_time = 400};
                else if (e.kind == EntityKind::wolf || e.kind == EntityKind::bee || e.kind == EntityKind::polar_bear) {
                    auto& data = e.mob().edit_equipped().profile;
                    const auto rage = [](auto& mind) { mind.angry_at = player; mind.anger = 400; };
                    if (e.kind == EntityKind::wolf) rage(wild::as<wild::Wolf>(data));
                    else if (e.kind == EntityKind::bee) rage(wild::as<wild::Bee>(data));
                    else rage(wild::as<wild::PolarBear>(data));
                } else {
                    e.mob().angry_at = player;
                    e.mob().anger_time = 400;
                }
                g.open(state);
                g.step({PlayerHurt{player, 1000, static_cast<std::uint8_t>(Harm::kill)}});
                for (int n = 0; n < 5; ++n) state = g.step();
                const auto& after = state.level(DimensionId::overworld).entities;
                const auto it = std::ranges::find_if(after, [&](const Entity& x) { return x.kind == kind; });
                const std::string name(entity_kind_name(kind));
                require(it != after.end(), name);
                require((grudge(*it) == PlayerKey{}) == forgiving, name + (forgiving ? " forgives" : " remembers"));
            }
}
} // namespace
