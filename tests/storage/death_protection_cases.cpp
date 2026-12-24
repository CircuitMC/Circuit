// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <cmath>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;
namespace storage = circuit::storage;

constexpr circuit::entity::Uuid ns{463, 479};
constexpr PlayerKey player{37, 17};
constexpr Vec3 feet{1.5, 1, 1.5};
constexpr std::uint8_t main_slot = hotbar_first + 4;
const ItemStack totem{items::totem_of_undying, 1};

PlayerHurt damage_by(Harm harm, float amount = 1000) {
    return {player, amount, static_cast<std::uint8_t>(harm)};
}

struct Injury {
    const VersionBundle& bundle;
    storage::Checkpoint checkpoint;
    runtime::EngineOptions options;
    std::unique_ptr<runtime::Engine> oracle, server;
    Admissions admit;

    Injury(const char* release, ItemStack main, ItemStack other, std::shared_ptr<const GameData> data = {},
           std::string_view rules = portal_rules)
        : bundle(**BundleRegistry::select_for_replay(release, rules)),
          checkpoint{release, std::string(rules), 7, {}, {}} {
        auto& world = checkpoint.state;
        world.entity_namespace = ns;
        world.next_entity_id = 1;
        options.overworld_floor_y = 0;
        options.data = std::move(data);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, options, &world);
        server = runtime::server_engine_factory()(bundle, 7, options, &world);
        step({ticket(1, {}, 0), SetGameRule{"naturalRegeneration", 0}, SetGameRule{"keepInventory", 1},
              PlayerPresence{player, feet, false, true, 4}, SetPlayerSlot{player, main_slot, main},
              SetPlayerSlot{player, offhand_slot, other}, PlayerMode{player, 0}});
    }

    PlayerInventory step(std::vector<CommandBody> commands) {
        const auto restored = storage::decode_checkpoint(storage::encode_checkpoint(checkpoint),
                                                          {.expected_entity_namespace = ns}).value();
        auto strict = runtime::strict_engine_factory()(bundle, 7, options, &restored.state);
        const TickInput frame{checkpoint.state.time + 1, admit(std::move(commands))};
        const auto decoded = decode_tick_input(encode_tick_input(frame)).value();
        server->advance(frame.commands);
        oracle->advance(frame.commands);
        strict->advance(decoded.commands);
        checkpoint.state = oracle->dump();
        require(strict->dump() == checkpoint.state && server->dump() == checkpoint.state &&
                strict->trace() == oracle->trace() && strict->changes() == oracle->changes() &&
                strict->persistence() == oracle->persistence() && strict->events() == oracle->events() &&
                server->events() == strict->events(), "damage after cold load and command replay");
        require(of_kind(server->events(), TraceKind::command_rejected).empty(), "accepted damage fixture");
        for (const auto& event : server->events()) {
            const auto* record = server->death_protection(event.key);
            const auto* reference = oracle->death_protection(event.key);
            const auto* actual = strict->death_protection(event.key);
            if (event.kind != TraceKind::death_protection) {
                require(!record && !reference && !actual, "no unrelated activation");
                continue;
            }
            require(record && actual && reference, "receipt for every activation");
            for (const auto* other : {reference, actual})
                require(record->origin == other->origin && record->actions.size() == other->actions.size() &&
                        record->prior == other->prior && record->landings == other->landings &&
                        record->rejected == other->rejected, "replayed protection outcomes");
        }
        require(storage::decode_checkpoint(storage::encode_checkpoint(checkpoint),
                                           {.expected_entity_namespace = ns}) == checkpoint, "restorable injury");
        return checkpoint.state.players.front();
    }

    void activation(int hand) const {
        const auto events = of_kind(server->events(), TraceKind::death_protection);
        if (hand < 0) {
            require(events.empty(), "no death protection event");
            return;
        }
        require(events.size() == 1 && events[0].a == player.hi && events[0].b == player.lo &&
                events[0].c == static_cast<std::uint64_t>(hand) && events[0].pos == block_of(feet),
                "exactly one activation, at this player and hand");
        for (const auto& hit : of_kind(server->events(), TraceKind::player_hurt))
            require(!(hit.c & hurt_event::killed), "a saved player is not reported dead");
    }
};

CIRCUIT_TEST("death protection chooses the selected hand and clears old effects before granting the totem levels") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Injury run(id, totem, totem);
        const auto speed = effects::id("speed").value();
        const auto before = run.step({PlayerEffect{player, speed, 1, 400}, damage_by(Harm::magic, 2)});
        require(before.avatar->living.health == 18 && before.slots[main_slot] == totem &&
                before.slots[offhand_slot] == totem, "ordinary injury does not spend either item");
        run.activation(-1);
        const auto after = run.step({damage_by(Harm::magic)});
        run.activation(0);
        const auto& avatar = *after.avatar;
        const auto& life = avatar.living;
        require(!life.dead && !avatar.last_death && life.health > 0 && life.absorption == 8 &&
                after.slots[main_slot].empty() && after.slots[offhand_slot] == totem, "main hand wins before death");
        require(life.effects.size() == 3 && !living::amplifier(life, speed) &&
                living::amplifier(life, effects::id("regeneration").value()) == 1 &&
                living::amplifier(life, effects::id("absorption").value()) == 1 &&
                living::amplifier(life, effects::id("fire_resistance").value()) == 0, "default effects");
        const auto next = run.step({damage_by(Harm::fall, 3000)});
        run.activation(1);
        require(next.slots[offhand_slot].empty() && !next.avatar->living.dead, "second blow spends the other hand");
    }
}

CIRCUIT_TEST("death protection ignores generic kill and out of world and leaves older replays unchanged") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        for (const auto cause : {Harm::kill, Harm::void_, Harm::magic}) {
            const bool historical = cause == Harm::magic;
            Injury run(id, totem, totem, {}, historical ? player_rules : portal_rules);
            const auto after = run.step({damage_by(cause)});
            run.activation(-1);
            require(after.avatar->living.dead && after.slots[main_slot] == totem &&
                    after.slots[offhand_slot] == totem, "bypass death with keepInventory");
            if (historical) require(!after.avatar->last_death, "the old replay has no death location");
            else require(after.avatar->last_death == DeathLocation{DimensionId::overworld, block_of(feet)},
                         "the bypass records the death location");
        }
    }
}

CIRCUIT_TEST("death protection accepts an empty effect list and consumes only one item from a held stack") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto data = std::make_shared<GameData>();
        data->death_protection_of = [](const ItemStack& stack) -> std::optional<GameData::DeathProtection> {
            if (stack.item == items::stone) return GameData::DeathProtection{};
            return std::nullopt;
        };
        Injury run(id, totem, {items::stone, 3}, data);
        const auto speed = effects::id("speed").value();
        const auto after = run.step({PlayerEffect{player, speed, 1, 80}, damage_by(Harm::cactus)});
        run.activation(1);
        const auto& life = after.avatar->living;
        require(after.slots[main_slot] == totem && after.slots[offhand_slot] == ItemStack{items::stone, 2} &&
                life.health == 1 && !life.dead && life.effects.size() == 1 && living::amplifier(life, speed) == 1,
                "the callback controls removal, default effects and stack size");
    }
}

CIRCUIT_TEST("death protection during an effect tick replaces the active damage list without aging new effects") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Injury run(id, {items::stone, 1}, totem);
        const auto after = run.step({PlayerEffect{player, effects::id("instant_damage").value(), 3, 1}});
        run.activation(1);
        const auto& life = after.avatar->living;
        require(after.slots[offhand_slot].empty() && !life.dead && life.health == 1 &&
                life.effects.size() == 3 && life.absorption == 8, "lethal effect spends one totem");
        for (const auto& e : life.effects) {
            const auto duration = e.id == effects::id("regeneration").value() ? 900 :
                                  e.id == effects::id("absorption").value() ? 100 : 800;
            require(e.levels.size() == 1 && e.levels[0].duration == duration, "full first interval");
        }
        const auto next = run.step({});
        run.activation(-1);
        require(next.avatar->living.health == 2 && next.avatar->living.effects.size() == 3, "first regeneration pulse");
    }
}


CIRCUIT_TEST("death protection keeps distinct events for repeated lethal hits during the same hurt cooldown") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Injury run(id, totem, totem);
        const auto after = run.step({damage_by(Harm::magic, 100), damage_by(Harm::magic, 100),
                                     damage_by(Harm::magic, 180)});
        const auto events = of_kind(run.server->events(), TraceKind::death_protection);
        require(events.size() == 2 && events[0].c == 0 && events[1].c == 1 && events[0].key < events[1].key &&
                of_kind(run.server->events(), TraceKind::player_hurt).size() == 1, "two protections but one fresh hit");
        const auto* first = run.server->death_protection(events[0].key);
        const auto* second = run.server->death_protection(events[1].key);
        require(first && second && first != second && first->prior.empty() && second->prior.size() == 3 &&
                first->actions.size() == 2 && second->actions.size() == 2, "effects before each charge");
        require(after.slots[main_slot].empty() && after.slots[offhand_slot].empty() &&
                after.avatar->living.health == 2 && after.avatar->living.absorption == 8,
                "regeneration pulses in the first update after a command");
        run.step({});
        require(!run.server->death_protection(events[0].key) && !run.oracle->death_protection(events[1].key),
                "the following tick forgets both presentations");
    }
}

CIRCUIT_TEST("death protection can cause a second lethal effect while the first hand is already spent") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (bool available : {false, true}) {
        auto data = std::make_shared<GameData>();
        data->death_protection_of = [](const ItemStack& stack) -> std::optional<GameData::DeathProtection> {
            if (stack.item == items::totem_of_undying) return food::totem();
            return GameData::DeathProtection{
                food::ApplyEffects{{{effects::id("poison").value(), {0, 20}}}, 0.f},
                food::ApplyEffects{{{effects::id("instant_damage").value(), {4, 1}}}}
            };
        };
        Injury run(id, {items::stone, 1}, available ? totem : ItemStack{}, data);
        const auto after = run.step({damage_by(Harm::magic, 32)});
        const auto events = of_kind(run.server->events(), TraceKind::death_protection);
        require(events.size() == (available ? 2U : 1U) && events.front().c == 0 &&
                run.server->death_protection(events.front().key)->actions.size() == 1, "omit the failed probability group");
        require(after.slots[main_slot].empty() && after.slots[offhand_slot].empty() &&
                after.avatar->living.dead != available, "the effect damages the player in the same update");
        if (available)
            require(events.back().c == 1 && after.avatar->living.health == 1 && after.avatar->living.absorption == 8,
                    "the second use happens during effects and does not age its new levels");
    }
}

CIRCUIT_TEST("death protection resolves ordered random teleports and moves the stored presence once per landing") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto data = std::make_shared<GameData>();
        data->death_protection_of = [](const ItemStack&) {
            return GameData::DeathProtection{food::Teleport{.25f}, food::PlaySound{{std::byte{1}}}, food::Teleport{.25f}};
        };
        Injury run(id, {items::stone, 1}, {}, data);
        const auto after = run.step({damage_by(Harm::magic)});
        run.activation(0);
        const auto event = of_kind(run.server->events(), TraceKind::death_protection).at(0);
        const auto* actual = run.server->death_protection(event.key);
        require(actual && actual->origin == feet && actual->actions.size() == 3 &&
                std::holds_alternative<food::PlaySound>(actual->actions[1]) &&
                actual->landings.size() == 2 && actual->rejected.size() == 2, "one result per attempted action");
        Vec3 at = feet;
        for (std::size_t i = 0; i < actual->landings.size(); ++i) {
            for (const auto rejected : actual->rejected[i]) require(rejected.y < 1, "only the floor can block a trial");
            const auto to = actual->landings[i];
            require(to && std::abs(to->x - at.x) <= .125 && std::abs(to->z - at.z) <= .125 && to->y >= 1 &&
                    std::abs(to->y - at.y) <= .125 && *to != at, "fractional movement is relative to the previous landing");
            at = *to;
        }
        require(after.avatar->position == at && run.checkpoint.state.overworld().presences.front().position == at,
                "player and pressure-plate presence agree after two hops");
    }
}
} // namespace
