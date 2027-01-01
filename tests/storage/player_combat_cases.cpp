// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/world_directory.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <span>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;
namespace storage = circuit::storage;

constexpr circuit::entity::Uuid ns{11, 90};
constexpr PlayerKey alice{1, 1}, bob{2, 2}, carol{3, 3};
constexpr Vec3 west{1.5, 1, 1.5}, east{3.5, 1, 1.5}, south{3.5, 1, 2.5};

WorldDump initial() {
    WorldDump state;
    state.entity_namespace = ns;
    state.next_entity_id = 1;
    return state;
}

ItemStack item(std::string_view name) { return {items::by_name(name).value(), 1}; }

struct Fight {
    const VersionBundle& bundle;
    runtime::EngineOptions options;
    storage::Checkpoint before;
    std::unique_ptr<runtime::Engine> oracle, server;
    Admissions admit;

    Fight(const char* id, std::shared_ptr<const GameData> data = {}, std::string_view rules = player_rules)
        : bundle(**BundleRegistry::select_for_replay(id, rules)), before{id, std::string(rules), 7, initial(), {}} {
        options.overworld_floor_y = 0;
        options.data = std::move(data);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, options, &before.state);
        server = runtime::server_engine_factory()(bundle, 7, options, &before.state);
        step({ticket(1, {}, 0), SetGameRule{"naturalRegeneration", 0}, PlayerPresence{alice, west}, PlayerMode{alice, 0},
              PlayerPresence{bob, east}, PlayerMode{bob, 0}, PlayerPresence{carol, south}, PlayerMode{carol, 0}});
    }

    void step(std::vector<CommandBody> commands) {
        const auto input = admit(std::move(commands));
        const auto snapshot = storage::decode_checkpoint(storage::encode_checkpoint(before), {.expected_entity_namespace = ns}).value();
        auto strict = runtime::strict_engine_factory()(bundle, 7, options, &snapshot.state);
        oracle->advance(input);
        strict->advance(input);
        server->advance(input);
        before.state = oracle->dump();
        require(strict->dump() == before.state && server->dump() == before.state, "combat state after restore");
        require(strict->trace() == oracle->trace() && strict->events() == oracle->events() &&
                strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(),
                "restored strict combat observations");
        require(server->trace().empty() && server->events() == strict->events(), "ordered combat without diagnostics");
    }

    PlayerInventory inv(PlayerKey key) const { return server->player(key).value(); }
    float health(PlayerKey key) const { return inv(key).avatar->living.health; }
    auto strikes() const { return of_kind(server->events(), TraceKind::player_strike); }
};

CIRCUIT_TEST("statistics record lethal damage before health clamping and a separate death screen clock") {
    using enum circuit::contracts::StatisticKind;
    using enum circuit::contracts::StatisticAction;
    using circuit::contracts::PlayerStatistic;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Fight f(game, {}, portal_rules);
        f.step({PlayerHurt{alice, 100, static_cast<std::uint8_t>(Harm::magic)},
                PlayerHurt{bob, 1000, static_cast<std::uint8_t>(Harm::kill)}});
        const auto hit = f.inv(alice).statistics;
        require(hit.get(custom, "minecraft:damage_taken") == 1000 &&
                hit.get(custom, "minecraft:deaths") == 1 &&
                hit.group(custom).at("minecraft:time_since_death") == 0 &&
                hit.group(custom).at("minecraft:time_since_rest") == 0 &&
                !f.inv(bob).statistics.group(custom).contains("minecraft:damage_taken"),
                "overkill contributes the full damage while the kill command awards no damage");
        f.step({PlayerStatistic{alice, death_screen}, PlayerStatistic{bob, leave}});
        const auto next = f.inv(alice).statistics;
        require(next.get(custom, "minecraft:play_time") == hit.get(custom, "minecraft:play_time") + 1 &&
                next.get(custom, "minecraft:time_since_rest") == 1 &&
                next.get(custom, "minecraft:time_since_death") == 0 &&
                f.inv(bob).statistics.get(custom, "minecraft:leave_game") == 1 &&
                !next.group(custom).contains("minecraft:leave_game"), "two independent players after restart");
        Fight legacy(game);
        legacy.step({PlayerHurt{alice, 100, static_cast<std::uint8_t>(Harm::magic)}});
        require(legacy.inv(alice).statistics.empty(), "older rule sets retain the old snapshot");
    }
}

CIRCUIT_TEST("a blow counts apart what the victim's resistance and absorption took") {
    using enum circuit::contracts::StatisticKind;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Fight f(game, {}, portal_rules);
        f.step({PlayerEffect{bob, effects::id("resistance").value(), 0, 600},
                PlayerEffect{carol, effects::id("absorption").value(), 0, 600}});
        f.step({PlayerAttack{alice, bob, 40}});
        const auto first = f.inv(alice).statistics;
        require(first.get(custom, "minecraft:damage_dealt") == 8 && first.get(custom, "minecraft:damage_dealt_resisted") == 2 &&
                !first.get(custom, "minecraft:damage_dealt_absorbed"), "a fifth of one point resisted");
        for (int i = 0; i < 20; ++i) f.step({});
        f.step({PlayerAttack{alice, carol, 40}});
        const auto second = f.inv(alice).statistics;
        require(second.get(custom, "minecraft:damage_dealt") == 8 && second.get(custom, "minecraft:damage_dealt_resisted") == 2 &&
                second.get(custom, "minecraft:damage_dealt_absorbed") == 10, "one point absorbed whole");
    }
}

CIRCUIT_TEST("statistics measure accepted movement in centimetres with release-specific landings") {
    using enum circuit::contracts::StatisticKind;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Fight f(game, {}, portal_rules);
        f.step({PlayerMove{alice, {2.5, 1, 2.5}, 0, 0, true}, PlayerMove{alice, {25, 1, 2.5}, 0, 0, true}});
        const auto start = f.inv(alice).statistics;
        require(start.get(custom, "minecraft:walk_one_cm") == 141, "round the diagonal and ignore rejected moves");
        f.step({PlayerMove{alice, {2.75, 9, 2.5}}, PlayerMove{alice, {3.01, 5, 2.5}},
                PlayerMove{alice, {3.01, 1, 2.5}, 0, 0, true}});
        const auto after = f.inv(alice).statistics;
        require(after.get(custom, "minecraft:jump") == 1 &&
                after.get(custom, "minecraft:fly_one_cm") == 26 &&
                after.get(custom, "minecraft:fall_one_cm") == (f.bundle.protocol == 769 ? 400 : 800),
                "a 25 cm drift earns nothing and only 772 includes the landing segment");
    }
}

CIRCUIT_TEST("player combat retains rejected commands and pins player input bytes in the replay and WAL") {
    const TickInput respawn{1, {{1, PlayerRespawn{alice, {1, 0, -2}}}}};
    const TickInput attack{1, {{1, PlayerAttack{alice, bob, 0x4030201, 45, true}}}};
    const TickInput drink{1, {{1, ConsumeItem{alice, 36, ItemStack{1, 1}, false, {}, true}}}};
    const TickInput sneak{1, {{1, PlayerSneak{alice}}}};
    const std::uint8_t crouch[]{
        1,0,0,0,0,0,0,0, 1,0,0,0, 1,0,0,0,0,0,0,0, 58,0,
        1,0,0,0,0,0,0,0, 1,0,0,0,0,0,0,0};
    const std::uint8_t reborn[]{
        1,0,0,0,0,0,0,0, 1,0,0,0, 1,0,0,0,0,0,0,0, 54,0,
        1,0,0,0,0,0,0,0, 1,0,0,0,0,0,0,0,
        0,0,0,0,0,0,240,63, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,192};
    const std::uint8_t hit[]{
        1,0,0,0,0,0,0,0, 1,0,0,0, 1,0,0,0,0,0,0,0, 55,0,
        1,0,0,0,0,0,0,0, 1,0,0,0,0,0,0,0,
        2,0,0,0,0,0,0,0, 2,0,0,0,0,0,0,0, 1,2,3,4,45,1};
    const std::uint8_t potion[]{
        1,0,0,0,0,0,0,0, 1,0,0,0, 1,0,0,0,0,0,0,0, 57,0,
        1,0,0,0,0,0,0,0, 1,0,0,0,0,0,0,0,
        36, 1,0, 1, 0,0, 0,0,0,0, 0,
        0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0};
    auto old = std::to_array(potion);
    old[20] = 42;
    const TickInput separate{1, {{1, ConsumeItem{alice, 36, ItemStack{1, 1}, false, {}}}}};
    const auto legacy = std::as_bytes(std::span(old));
    require(std::ranges::equal(encode_tick_input(separate), legacy) &&
            decode_tick_input(legacy, {}, true, true, true, false).value() == separate, "tag 42 retains its original encoding");
    using Fixture = std::pair<TickInput, std::span<const std::uint8_t>>;
    for (const auto& [input, frozen] : {Fixture{respawn, reborn}, Fixture{attack, hit}, Fixture{drink, potion}, Fixture{sneak, crouch}}) {
        const auto bytes = std::as_bytes(frozen);
        require(std::ranges::equal(encode_tick_input(input), bytes) && decode_tick_input(bytes).value() == input, "fixed tick bytes");
        require(!decode_tick_input(bytes, {}, true, true, true, false) && !decode_tick_input(bytes.first(bytes.size() - 1)),
                "no legacy or incomplete records");
        for (auto id : {"java-1.21.4", "java-1.21.8"}) {
            const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
            ReplayLog log{id, std::string(player_rules), 7, {input}, std::string(bundle.rules->block_registry)};
            const auto encoded = encode_replay(log).value();
            require(encoded.size() >= bytes.size() && encoded.at(4) == std::byte{25} &&
                    std::ranges::equal(std::span(encoded).last(bytes.size()), bytes) && decode_replay(encoded).value() == log,
                    "v14 replay");
            MemoryFilesystem fs;
            {
                storage::WorldDirectory dir(fs, "/active", id, log.rules_id, ns);
                dir.checkpoint({id, log.rules_id, 7, initial(), {}}).value();
                dir.append(input, true).value();
            }
            auto durable = fs.crashed();
            const auto names = durable.list("/active").value();
            const auto segment = std::ranges::find_if(names, [](const auto& name) { return name.starts_with("wal-"); });
            require(segment != names.end(), "WAL segment");
            const auto wal = durable.read_file(Path("/active") / *segment).value();
            require(wal.size() == bytes.size() + 24 && wal.at(7) == std::byte{18} &&
                    std::ranges::equal(std::span(wal).subspan(24), bytes), "exact WAL 18 payload");
            const auto recovery = storage::WorldDirectory(durable, "/active", id, log.rules_id, ns).recover().value().value();
            require(recovery.inputs == log.ticks && recovery.notes.empty(), "synced input survives a crash");
            log.rules_id = std::string(identity_rules);
            require(!encode_replay(log), "no player inputs in v13");
            storage::WorldDirectory old(fs, "/old", id, log.rules_id, ns);
            old.checkpoint({id, log.rules_id, 7, initial(), {}}).value();
            require(!old.append(input, true) && !old.last_tick(), "v13 log refuses player input");
            old.append({1, {}}, true).value();
            log.rules_id = (*BundleRegistry::select_for_simulation(id))->rules->id;
            require(!encode_replay(log), "no player inputs in v12");
            storage::WorldDirectory first(fs, "/v12", id, log.rules_id);
            first.checkpoint({id, log.rules_id, 7, {}, {}}).value();
            require(!first.append(input, true) && !first.last_tick(), "v12 log refuses player input");
            first.append({1, {}}, true).value();
        }
    }
    auto bad = encode_tick_input(attack);
    bad.back() = std::byte{2};
    require(!decode_tick_input(bad), "reserved attack flags");
}

void check_pickup(const char* id) {
    Fight f(id);
    const auto stone = item("minecraft:stone");
    const PickUp take{alice, {1}, hotbar_first, false};
    const PickUp collect{alice, {2}, hotbar_first, false};
    f.step({SpawnItem{west, {}, stone}, SummonEntity{"minecraft:experience_orb", west, {}, 80, 0, 7}});
    const auto refused = [&] {
        const auto errors = of_kind(f.server->events(), TraceKind::command_rejected);
        const auto inv = f.inv(alice);
        require(errors.size() == 2 && errors[0].b == static_cast<std::uint64_t>(ErrorCode::not_usable) &&
                errors[1].b == errors[0].b, "both pickup requests must be refused");
        require(inv.slots[hotbar_first].empty() && inv.xp_total == 0 && inv.xp_ready == 0,
                "rejection does not transfer the stack, experience or cooldown");
        const auto stack = f.server->entity(DimensionId::overworld, {1});
        const auto orb = f.server->entity(DimensionId::overworld, {2});
        require(stack && stack->item().stack == stone && orb && orb->orb().orbs == 1, "both entities remain available");
    };
    f.step({PlayerHurt{alice, 1000, static_cast<std::uint8_t>(Harm::kill)}, take, collect});
    require(f.inv(alice).avatar->living.dead, "the lethal command ran first");
    refused();
    f.step({PlayerRespawn{alice, west}, PlayerMode{alice, 3}, take, collect});
    refused();
    f.step({PlayerMode{alice, 0}, PlayerPresence{alice, {}, false, false}, take, collect});
    refused();
    const auto ready = f.server->time() + 2;
    f.step({PlayerResume{alice, 0}, take, collect});
    const auto inv = f.inv(alice);
    require(of_kind(f.server->events(), TraceKind::command_rejected).empty() &&
            inv.slots[hotbar_first] == stone && inv.xp_total == 7 && inv.xp_ready == ready &&
            !f.server->entity(DimensionId::overworld, {1}) && !f.server->entity(DimensionId::overworld, {2}),
            "a live player in the level can take both after rejoining");
}

CIRCUIT_TEST("pickup after a death, mode change or disconnect in one batch on 1.21.4") { check_pickup("java-1.21.4"); }
CIRCUIT_TEST("pickup after a death, mode change or disconnect in one batch on 1.21.8") { check_pickup("java-1.21.8"); }

CIRCUIT_TEST("pickup uses the mode and hotbar slot at its place in the command batch") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Fight f(id);
        const auto stone = item("minecraft:stone");
        f.step({SpawnItem{west, {}, stone}, SummonEntity{"minecraft:experience_orb", west, {}, 80, 0, 7}, PlayerMode{alice, 1}});
        f.step({PlayerMode{alice, 0}, PickUp{alice, {1}, 36, true}, PickUp{alice, {2}, 36, true}});
        require(of_kind(f.server->events(), TraceKind::command_rejected).size() == 2, "no stale creative pickup");
        f.step({PlayerResume{alice, 1}, PickUp{alice, {1}, 36}, PickUp{alice, {2}, 36}});
        require(of_kind(f.server->events(), TraceKind::command_rejected).size() == 2, "no stale hand for pickup or mending");
        f.step({PlayerMode{alice, 1}, PlayerResume{alice, 2}, PickUp{alice, {1}, 38, true}, PickUp{alice, {2}, 38, true}});
        const auto inv = f.inv(alice);
        require(of_kind(f.server->events(), TraceKind::command_rejected).empty() && inv.xp_total == 7 &&
                inv.slots[hotbar_first] == stone, "the current creative player can collect immediately");
    }
}

CIRCUIT_TEST("pickup by an inventory without an active avatar is preserved in v12 and v13") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto legacy = (*BundleRegistry::select_for_simulation(id))->rules->id;
        for (auto rules : {legacy, identity_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay(id, rules);
            auto state = initial();
            if (rules == legacy) state.entity_namespace.reset();
            auto engine = runtime::strict_engine_factory()(bundle, 7, {}, &state);
            auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, {}, &state);
            Admissions admit;
            const auto step = [&](std::vector<CommandBody> commands) {
                const auto input = admit(std::move(commands));
                engine->advance(input);
                oracle->advance(input);
                require(engine->dump() == oracle->dump() && engine->trace() == oracle->trace() &&
                        of_kind(engine->events(), TraceKind::command_rejected).empty(), "legacy history");
            };
            step({ticket(1, {}, 0)});
            const auto stone = item("minecraft:stone");
            step({SpawnItem{west, {}, stone}, SummonEntity{"minecraft:experience_orb", west, {}, 80, 0, 7}});
            step({PickUp{alice, {1}, hotbar_first}, PickUp{alice, {2}, hotbar_first}});
            const auto inv = engine->player(alice).value();
            require(!inv.avatar && inv.slots[hotbar_first] == stone && inv.xp_total == 7, "legacy inventory pickup");
        }
    }
}

CIRCUIT_TEST("sneaking on magma applies only to the active player and only to this tick") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Fight f(id);
        const auto block = registry::find_block(f.bundle.schema.content_release, "magma_block").value();
        const auto magma = BlockState::registered(registry::block(block).default_state);
        constexpr Vec3 left{1.5, 2, 1.5}, right{3.5, 2, 1.5};
        f.step({place({1, 1, 1}, magma), place({3, 1, 1}, magma),
                PlayerPresence{alice, left}, PlayerPresence{bob, right},
                PlayerMove{alice, left, 0, 0, true}, PlayerMove{bob, right, 0, 0, true},
                PlayerSneak{alice}, PlayerSneak{alice}, PlayerResume{alice, 1}});
        require(f.health(alice) == 20 && f.health(bob) == 19 && f.inv(alice).avatar->held == 1,
                "the key does not affect other players or a slot selection");
        for (int t = 0; t < 40; ++t) {
            f.step({PlayerSneak{alice}, PlayerSneak{bob}});
            require(f.health(alice) == 20 && f.health(bob) == 19 &&
                    of_kind(f.server->events(), TraceKind::player_hurt).empty(), "client/fire, two seconds crouching");
        }
        f.step({PlayerSneak{bob}});
        require(f.health(alice) == 19 && f.health(bob) == 19 &&
                of_kind(f.server->events(), TraceKind::player_hurt).size() == 1, "standing up hurts at once");
        f.step({PlayerSneak{bob}, PlayerPresence{bob, {}, false, false}, PlayerSneak{bob}, PlayerResume{bob, 0},
                PlayerMove{bob, right, 0, 0, true}, PlayerMode{carol, 3}, PlayerSneak{carol}});
        require(f.health(bob) == 18 && of_kind(f.server->events(), TraceKind::command_rejected).size() == 2,
                "no sneak from an earlier connection, an offline player or a spectator");

        constexpr Vec3 high{1.5, 9, 1.5};
        f.step({place({1, 1, 1}, blocks::slime()), PlayerPresence{alice, high}, PlayerMove{alice, left},
                PlayerMove{alice, left, 0, 0, true}});
        require(f.health(alice) == 19, "slime cushions a normal landing");
        for (int t = 0; t < 10; ++t) f.step({});
        f.step({PlayerPresence{alice, high}, PlayerMove{alice, left}, PlayerSneak{alice}, PlayerMove{alice, left, 0, 0, true}});
        require(f.health(alice) == 15, "sneaking at landing bypasses the slime cushion");
    }
}

CIRCUIT_TEST("visible rain extinguishes a burning player on the threshold tick, including after restore") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Fight f(id);
        constexpr BlockPos a{1, 1, 1}, b{3, 1, 1}, roof{3, 3, 1};
        f.step({place(a, lava_source()), place(b, lava_source()), place(roof, blocks::stone())});
        f.step({place(a, blocks::air()), place(b, blocks::air()), SetWeather{WeatherKind::rain, 200}});
        const auto burning = [&](PlayerKey player) { return f.inv(player).avatar->living.fire_ticks > 0; };
        for (int i = 1; i <= 20; ++i) {
            if (i != 1) f.step({});
            const auto& weather = f.before.state.weather;
            require(weather.raining && (weather.rain_level > 0.2f) == (i == 20), "rain crosses the visible threshold");
            require(burning(alice) == (i < 20) && burning(bob), "only the exposed player goes out");
        }
        f.step({place(roof, blocks::air())});
        require(!burning(bob), "removing the roof admits rain in the same tick");
    }
}

CIRCUIT_TEST("a turtle shell refreshes from equipment at the tick boundary in creative and survival") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Fight f(id);
        const auto shell = item("minecraft:turtle_helmet");
        const auto effect = effects::id("water_breathing").value();
        const auto remaining = [&] {
            const auto inv = f.inv(alice);
            const auto& active = inv.avatar->living.effects;
            if (active.empty()) return 0;
            require(active.size() == 1 && active.front().id == effect, "only water breathing");
            return active.front().levels.front().duration;
        };
        f.step({PlayerMode{alice, 1}, SetPlayerSlot{alice, 5, shell}});
        require(remaining() == 0, "new equipment takes effect next tick");
        f.step({});
        require(remaining() == 199, "a creative player out of water receives the effect");
        f.step({PlayerMode{alice, 0}});
        require(remaining() == 199, "the effect refreshes in survival");
        f.step({PlayerMode{alice, 1}, SetPlayerSlot{alice, 5, {}}});
        require(remaining() == 199, "one final refresh before removal");
        f.step({PlayerMode{alice, 0}, SetPlayerSlot{alice, 5, shell}});
        require(remaining() == 198, "equipping in survival does not refresh immediately");
        f.step({SetPlayerSlot{alice, 5, {}}, SetPlayerSlot{alice, 5, shell}});
        require(remaining() == 199, "a same-tick swap keeps the prior equipment");
        constexpr BlockPos eyes{1, 2, 1};
        f.step({place(eyes, blocks::water_source())});
        require(remaining() == 198, "immersed eyes stop the refresh");
        f.step({place(eyes, blocks::air()), SetPlayerSlot{alice, 5, {}}});
        require(remaining() == 199, "the water is current but the shell was already worn");
        f.step({});
        require(remaining() == 198, "the effect runs down after removal");
    }
}

CIRCUIT_TEST("player combat resolves only a matching held potion, with effects and the bottle on one tick") {
    const auto speed = effects::id("speed").value();
    const auto heal = effects::id("instant_health").value();
    const auto potion = item("minecraft:potion");
    const auto bottle = item("minecraft:glass_bottle");
    const auto stone = item("minecraft:stone");
    auto data = std::make_shared<GameData>();
    data->item_effects_of = [=](const ItemStack& held) {
        require(held == potion, "read the actual held potion");
        return GameData::ItemEffects{{heal, {0, 1}}, {speed, {2, 50, true, false, true}}};
    };
    const ConsumeItem drink{alice, 36, potion, false, west, true};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Fight unavailable(id);
        unavailable.step({SetPlayerSlot{alice, 36, potion}, drink});
        require(unavailable.inv(alice).slots[36] == potion, "no effects codec does not consume");
        Fight f(id, data);
        f.step({PlayerHurt{alice, 10, static_cast<std::uint8_t>(Harm::fall)}, SetPlayerSlot{alice, 36, stone}, drink,
                ConsumeItem{alice, 36, stone, false, west, true}});
        require(f.health(alice) == 10 && f.inv(alice).slots[36] == stone, "stale and non-food commands rejected");
        f.step({SetPlayerSlot{alice, 36, potion}, ConsumeItem{alice, 36, potion, false, west}});
        require(f.health(alice) == 10 && f.inv(alice).avatar->living.effects.empty() && f.inv(alice).slots[36] == bottle,
                "historical tag 42 still relies on a separate effect command");
        f.step({SetPlayerSlot{alice, 36, potion}, drink, drink});
        const auto inv = f.inv(alice);
        require(inv.slots[36] == bottle && f.health(alice) == 14, "one debit and one instant heal");
        require(inv.avatar->living.effects == std::vector<effects::Effect>{{speed, {{2, 49, true, false, true}}}},
                "ambient, particle and icon flags are independent");
        f.step({PlayerMode{alice, 1}, SetPlayerSlot{alice, 45, potion}, ConsumeItem{alice, 45, potion, true, west, true}});
        require(f.inv(alice).slots[45] == potion && f.health(alice) == 18, "creative offhand keeps the potion");
    }
}

CIRCUIT_TEST("player combat rejects unavailable targets and stale or malformed actions without creating a player") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Fight f(id);
        f.step({PlayerAttack{alice, alice, 20}, PlayerAttack{alice, bob, -1}, PlayerAttack{alice, bob, 40, 46},
                PlayerAttack{alice, {4, 9}, 20}, PlayerRespawn{{4, 9}, west}, PlayerRespawn{alice, west},
                PlayerPresence{bob, {8.2, 1, 1.5}}, PlayerAttack{alice, bob, 20},
                PlayerPresence{bob, east, true}, PlayerAttack{alice, bob, 20},
                PlayerPresence{alice, {}, false, false}, PlayerAttack{alice, carol, 20}});
        require(of_kind(f.server->events(), TraceKind::command_rejected).size() == 9 && f.strikes().empty(), "reject invalid combat");
        require(!f.server->player({4, 9}) && f.health(alice) == 20 && f.health(bob) == 20 && f.health(carol) == 20, "no side effects");
    }
}

CIRCUIT_TEST("player combat applies held attributes only after the switch tick") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Fight f(id);
        const auto sword = item("minecraft:iron_sword");
        f.step({SetPlayerSlot{alice, 37, sword}, PlayerAttack{alice, bob, 20}});
        for (int i = 0; i < 5; ++i) f.step({});
        f.step({PlayerResume{alice, 1}, PlayerAttack{alice, bob, 6}});
        require(f.health(bob) == 19 && !(f.strikes().at(0).c & strike::hit) &&
                !f.inv(alice).slots[37].damage, "same-tick attack has fist attributes during hurt cooldown");
        f.step({PlayerAttack{alice, carol, 20}});
        require(f.health(carol) == 14 && f.inv(alice).slots[37].damage == 1, "sword active next tick");

        Fight switch_twice(id);
        switch_twice.step({SetPlayerSlot{alice, 36, sword}});
        switch_twice.step({PlayerResume{alice, 1}, SetPlayerSlot{alice, 36, {}}, PlayerResume{alice, 2},
                           PlayerAttack{alice, bob, 20}});
        require(switch_twice.health(bob) == 14, "the original item's attributes survive a second switch and removal");

        Fight rejoin(id);
        rejoin.step({SetPlayerSlot{alice, 36, sword}, PlayerResume{alice, 1}, PlayerPresence{alice, {}, false, false},
                     PlayerResume{alice, 2}, PlayerAttack{alice, bob, 20}});
        require(rejoin.health(bob) == 19, "an offline player retains no hotbar snapshot");
    }
}

CIRCUIT_TEST("player combat sword sweep, reach and attack cooldown preserve order on each version") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Fight f(id);
        f.step({SetPlayerSlot{alice, 36, item("minecraft:iron_sword")}, PlayerMove{alice, west, 0, 0, true},
                PlayerMove{bob, east, 0, 0, true}, PlayerMove{carol, south, 0, 0, true},
                PlayerAttack{alice, bob, 30}});
        const auto blows = f.strikes();
        require(blows.size() == 2 && blows[0].a == bob.hi && (blows[0].c & strike::sweep) && blows[0].c >> 32 == 3 &&
                blows[1].a == carol.hi && (blows[1].c & strike::secondary), "primary before sweep");
        require(!((blows[0].c | blows[1].c) & strike::knockback), "standing hit and sweep leave sprint unchanged");
        require(f.health(bob) == 14 && f.health(carol) == 19 && f.inv(alice).slots[36].damage == 1, "sword cost once");
        require(of_kind(f.server->events(), TraceKind::player_hurt).empty(), "melee already has strike records");
        const auto impulses = of_kind(f.server->events(), TraceKind::player_impulse);
        require(impulses.size() == 2 && bits_double(impulses[0].a) == 0.4 &&
                std::abs(bits_double(impulses[0].b) - 0.3608) < 1e-6, "standing knock");
        const auto factor = f.bundle.protocol < 772 ? 1.0 : 0.5;
        require(std::abs(bits_double(impulses[1].a) - 0.4 * factor * 2 / std::sqrt(5.0)) < 1e-6,
                "sweep and hurt knock order");
        f.step({PlayerAttack{alice, bob, 0}});
        require(f.health(bob) == 14 && f.inv(alice).slots[36].damage == 1 && !(f.strikes().at(0).c & strike::hit),
                "cooldown rejects the weak second swing");
        for (int i = 0; i < 10; ++i) f.step({});
        f.step({PlayerPresence{bob, {6.2, 1, 1.5}}, PlayerAttack{alice, bob, 100, 255, true}});
        require(f.health(bob) == 8 && (f.strikes().at(0).c & strike::sprint) && (f.strikes().at(0).c & strike::knockback),
                "charged sprint within observed reach");
    }
}

CIRCUIT_TEST("player combat keeps the raw damage window through a checkpoint") {
    // commands/damage on both releases starts the three magic hits at 19 health.
    constexpr auto magic = static_cast<std::uint8_t>(Harm::magic);
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Fight f(game, {}, portal_rules);
        f.step({PlayerHurt{alice, 1, magic}});
        for (int i = 0; i < 11; ++i) f.step({});
        f.step({PlayerHurt{alice, 2.5f, magic}, PlayerHurt{alice, 2.5f, magic}, PlayerHurt{alice, 4, magic}});
        require(f.health(alice) == 15 && f.inv(alice).avatar->living.last_hurt == 4, "only the raw excess counts");
        // Fight restores the strict engine before each step.
        f.step({PlayerHurt{alice, 4, magic}});
        require(f.health(alice) == 15 && of_kind(f.server->events(), TraceKind::player_hurt).empty(),
                "the stronger wound still protects against an equal hit after restore");
    }
}

CIRCUIT_TEST("player combat restores boosted health and absorption across a rejoin") {
    // client/attribute_rules measured 24 health and eight extra points on re-entry.
    const auto boost = effects::id("health_boost").value();
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Fight f(game, {}, portal_rules);
        f.step({PlayerEffect{alice, boost, 0, 600}, PlayerEffect{alice, effects::id("regeneration").value(), 5, 4},
                PlayerEffect{bob, effects::id("absorption").value(), 1, 600}});
        for (int i = 0; i < 3; ++i) f.step({});
        f.step({PlayerPresence{alice, {}, false, false}, PlayerPresence{bob, {}, false, false}});
        f.step({PlayerResume{alice, 0}, PlayerResume{bob, 0}});
        require(f.health(alice) == 24 && f.inv(bob).avatar->living.absorption == 8, "both bonuses survive re-entry");
        f.step({PlayerEffect{alice, boost, 0, 0}, PlayerHurt{bob, 7, static_cast<std::uint8_t>(Harm::fall)}});
        require(f.health(alice) == 20 && f.health(bob) == 20 && f.inv(bob).avatar->living.absorption == 1,
                "clearing the cap clamps health and the fall spends extra hearts first");
    }
}

CIRCUIT_TEST("a player's most recent attacker survives native restart and pauses while offline") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Fight old(id);
        old.step({PlayerAttack{alice, bob, 30}});
        require(old.inv(bob).profile.empty() && old.health(bob) < 20, "no new state in old combat replays");
        Fight f(id, {}, portal_rules);
        f.step({PlayerAttack{alice, bob, 30}});
        const circuit::entity::Uuid attacker{alice.hi, alice.lo};
        const auto fresh = f.inv(bob).profile.contact;
        require(fresh.player == alice && fresh.attacker == attacker && fresh.credit == 99 && fresh.elapsed == 1,
                "one active victim turn after an accepted strike");
        f.step({PlayerAttack{carol, bob, 30}});
        const auto prior = f.inv(bob).profile.contact;
        require(prior.credit == 98 && prior.player == alice && prior.elapsed == 2 && prior.attacker == attacker,
                "an equal hit during immunity does not replace the source");
        f.step({PlayerPresence{bob, {}, false, false}});
        f.step({});
        require(f.inv(bob).profile.contact == prior, "offline ticks do not advance either timer");
        f.step({PlayerResume{bob, 0}});
        for (int turn = 3; turn < 100; ++turn) f.step({});
        const auto last = f.inv(bob).profile.contact;
        require(last.attacker == attacker && last.elapsed == 100 && last.credit == 0, "one final attacker turn");
        f.step({});
        require(f.inv(bob).profile.contact.empty(), "both references expire");
        f.step({PlayerAttack{alice, bob, 30}, PlayerHurt{bob, 1000, static_cast<std::uint8_t>(Harm::kill)}});
        require(f.inv(bob).avatar->living.dead && f.inv(bob).profile.contact.attacker == attacker,
                "the death screen can still identify the last actor");
        f.step({PlayerRespawn{bob, east}});
        require(f.inv(bob).profile.contact.empty(), "respawn starts a new memory");
    }
}

CIRCUIT_TEST("player combat checks shield hand and facing before wear, axe disable and knockback") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        for (const bool axe : {true, false}) {
            Fight f(id);
            f.step({SetPlayerSlot{alice, 36, item(axe ? "minecraft:iron_axe" : "minecraft:iron_sword")},
                    SetPlayerSlot{bob, 45, item("minecraft:shield")}, PlayerMove{bob, east, 90, 0, true},
                    PlayerAttack{alice, bob, 30, 45, true}});
            const auto flags = f.strikes().at(0).c;
            require((flags & strike::sprint) && !(flags & strike::knockback), "blocking a sprint does not end it");
            require((flags & strike::blocked) && bool(flags & strike::disabled) == axe && !(flags & strike::hit), "blocked");
            require(f.health(bob) == 20 && f.inv(bob).slots[45].damage == (axe ? 10 : 7) &&
                    !f.inv(alice).slots[36].damage, "shield wear and no weapon wear");
            f.step({PlayerMove{bob, east, -90, 0, true}, PlayerAttack{alice, bob, 30, 45}});
            require(f.health(bob) == (axe ? 11 : 14) && !(f.strikes().at(0).c & strike::blocked), "facing away");
        }
    }
}

CIRCUIT_TEST("player combat removes multiple dead presences and respawns once through a checkpoint") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        for (const bool keep : {true, false}) {
            Fight f(id);
            f.step({SetGameRule{"keepInventory", keep}, SetPlayerSlot{alice, 36, item("minecraft:iron_sword")},
                    PlayerResume{bob, 3}, SetPlayerSlot{bob, 39, item("minecraft:stone")},
                    ChangeExperience{bob, 3, true, true}, PlayerEffect{bob, effects::id("speed").value(), 3, 200},
                    PlayerHurt{bob, 15, static_cast<std::uint8_t>(Harm::fall)},
                    PlayerHurt{carol, 19, static_cast<std::uint8_t>(Harm::fall)}});
            for (int i = 0; i < 10; ++i) f.step({});
            f.step({PlayerMove{alice, west, 0, 0, true}, PlayerAttack{alice, bob, 20}, PlayerAttack{bob, alice, 20}});
            require(f.health(bob) == 0 && f.health(carol) == 0 && f.before.state.overworld().presences.size() == 1 &&
                    of_kind(f.server->events(), TraceKind::command_rejected).size() == 1, "dead players leave immediately");
            const Vec3 spawn{8.5, 1, 3.5};
            f.step({PlayerRespawn{bob, {std::numeric_limits<double>::infinity(), 0, 0}}, PlayerRespawn{bob, spawn},
                    PlayerRespawn{bob, east}});
            const auto inv = f.inv(bob);
            PlayerAvatar reset;
            reset.position = spawn;
            reset.game_mode = 0;
            reset.held = 3;
            reset.living.ticks_alive = 1;
            require(inv.avatar == reset && inv.slots[39].empty() != keep && inv.xp_level == (keep ? 3 : 0),
                    "fresh life and effects, same key, selected hand and retained experience policy");
            require(of_kind(f.server->events(), TraceKind::command_rejected).size() == 2 &&
                    f.before.state.overworld().presences.size() == 2, "single respawn");
        }
    }
}

CIRCUIT_TEST("player combat drops items before experience and never repeats the award on respawn") {
    // client/xp_death: three levels and five points drop 21 points as 17, 3 and 1.
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Fight f(game, {}, portal_rules);
        f.step({SetPlayerSlot{alice, 36, {items::stone, 16}}, ChangeExperience{alice, 3, true, true},
                ChangeExperience{alice, 5, false, false}});
        f.step({PlayerHurt{alice, 1000, static_cast<std::uint8_t>(Harm::kill)}});
        const auto& drops = f.before.state.overworld().entities;
        require(drops.size() == 4 && drops[0].kind == EntityKind::item && drops[0].item().stack == ItemStack{items::stone, 16},
                "the inventory drops first");
        constexpr int points[]{17, 3, 1};
        for (std::size_t i = 0; i < std::size(points); ++i)
            require(drops[i + 1].kind == EntityKind::experience_orb && drops[i + 1].orb().experience == points[i],
                    "only the levels contribute to the award");
        f.step({PlayerRespawn{alice, {9.5, 1, 9.5}}});
        const auto body = f.inv(alice);
        require(!body.avatar->living.dead && body.slots[36].empty() && !body.xp_level && !body.xp_total &&
                !body.xp_progress && f.before.state.overworld().entities.size() == 4, "a single award through restart");
    }
}

CIRCUIT_TEST("player combat critical hits check movement, sprint and blindness") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        for (int variant = 0; variant < 3; ++variant) {
            Fight f(id);
            f.step({SetPlayerSlot{alice, 36, item("minecraft:iron_sword")}, PlayerPresence{alice, {1.5, 4, 1.5}},
                    PlayerMove{alice, {1.5, 2, 1.5}, 0, 0, false},
                    PlayerEffect{alice, effects::id("blindness").value(), 0, variant == 1 ? 100 : 0},
                    PlayerAttack{alice, bob, 20, 255, variant == 2}});
            const auto flags = f.strikes().at(0).c;
            require(f.health(bob) == (variant ? 14 : 11) && bool(flags & strike::critical) == (variant == 0) &&
                    bool(flags & strike::sprint) == (variant == 2), "only an unobstructed falling hit is critical");
        }
    }
}

CIRCUIT_TEST("player combat resolves enchanted damage, unbreaking, thorns, fire and a lethal reflection") {
    auto data = std::make_shared<GameData>();
    data->enchantments_of = [](const auto&, bool) {
        return std::vector<std::pair<std::uint32_t, int>>{{7, 1}, {8, 1}};
    };
    using enchantments::EntityEffect;
    auto& sword = data->enchantment_effects[7];
    sword.slots = enchantments::slot_bit(equipment::Slot::mainhand);
    sword.damage.emplace_back().operation.value.a = 3;
    sword.knockback.emplace_back().operation.value.a = 1;
    auto& spared = sword.item_damage.emplace_back();
    spared.chance.a = 1;
    spared.requirement.emplace().items = {"minecraft:iron_sword"};
    auto& fire = sword.post_attack.emplace_back();
    fire.affected = enchantments::Party::victim;
    fire.effects.emplace_back().a.a = 4;
    auto& helmet = data->enchantment_effects[8];
    helmet.slots = enchantments::slot_bit(equipment::Slot::head);
    auto& protect = helmet.protection.emplace_back();
    protect.operation.value.a = 5;
    protect.requirement.emplace().direct = true;
    auto& reflect = helmet.post_attack.emplace_back();
    reflect.enchanted = enchantments::Party::victim;
    auto& spikes = reflect.effects.emplace_back();
    spikes.kind = EntityEffect::Kind::damage;
    spikes.damage_type = "minecraft:thorns";
    spikes.a.a = spikes.b.a = 2;
    auto& cost = reflect.effects.emplace_back();
    cost.kind = EntityEffect::Kind::wear;
    cost.a.a = 2;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Fight weak(id, data);
        weak.step({SetPlayerSlot{alice, 36, item("minecraft:iron_sword")}, PlayerAttack{alice, bob, 0, 255, true}});
        const auto result = weak.strikes().at(0).c;
        require((result & strike::hit) && (result & strike::knockback) && !(result & strike::sprint),
                "a weak hit can still use enchanted knockback");
        for (const bool lethal : {false, true}) {
            Fight f(id, data);
            if (lethal) {
                f.step({PlayerHurt{alice, 18, static_cast<std::uint8_t>(Harm::fall)}});
                for (int i = 0; i < 10; ++i) f.step({});
            }
            f.step({SetPlayerSlot{alice, 36, item("minecraft:iron_sword")},
                    SetPlayerSlot{bob, 5, item("minecraft:iron_helmet")}, PlayerAttack{alice, bob, 30}});
            const auto hits = f.strikes();
            require(hits.size() == 2 && (hits[0].c & strike::enchanted) && (hits[1].c & strike::thorns) &&
                    hits[1].a == alice.hi && bool(hits[1].c & strike::killed) == lethal, "thorns after damage");
            require((hits[0].c & strike::knockback) && !(hits[1].c & strike::knockback), "no extra knockback on reflection");
            const auto received = damage::after_enchantments(damage::after_armor(9, 2, 0), 5);
            require(f.health(alice) == (lethal ? 0 : 18) && f.health(bob) == 20 - received, "melee protection");
            require(f.inv(bob).slots[5].damage == 4 && f.inv(alice).slots[36].empty() == lethal &&
                    !f.inv(alice).slots[36].damage, "armor and thorns wear, weapon spared");
            require(f.inv(bob).avatar->living.fire_ticks == (lethal ? damage::not_burning : 80), "ignition after burn");
            if (!lethal) {
                f.step({});
                require(f.inv(bob).avatar->living.fire_ticks == 79, "fire continues after restore");
            }
        }
    }
}

CIRCUIT_TEST("player combat reports non-melee cause and distinguishes fresh impacts from lethal cooldown damage") {
    static_assert(static_cast<unsigned>(TraceKind::player_hurt) == 36);
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Fight f(id);
        const auto cause = [](Harm h) { return static_cast<std::uint8_t>(h); };
        f.step({PlayerHurt{alice, 1, cause(Harm::magic)}, PlayerHurt{alice, 1, cause(Harm::drown)},
                PlayerHurt{alice, 40, cause(Harm::kill)}, PlayerEffect{bob, effects::id("instant_damage").value(), 0, 1}});
        const auto hits = of_kind(f.server->events(), TraceKind::player_hurt);
        require(hits.size() == 3 && hits[0].a == alice.hi && hits[0].b == alice.lo &&
                hits[0].c == (cause(Harm::magic) | hurt_event::fresh) &&
                hits[1].c == (cause(Harm::kill) | hurt_event::killed) && hits[2].a == bob.hi &&
                hits[2].c == (cause(Harm::magic) | hurt_event::fresh), "accepted causes in tick order");
        f.step({PlayerMove{carol, {3.5, 10, 2.5}, 0, 0, false}});
        f.step({PlayerMove{carol, south, 0, 0, false}});
        f.step({PlayerMove{carol, south, 0, 0, true}});
        const auto landed = of_kind(f.server->events(), TraceKind::player_hurt);
        require(landed.size() == 1 && landed[0].a == carol.hi &&
                landed[0].c == (cause(Harm::fall) | hurt_event::fresh | hurt_event::long_fall | hurt_event::big_fall),
                "supported landing decides fall message and sound");
    }
}

CIRCUIT_TEST("player mining charges only successful survival breaks and preserves the cost on restore") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Fight f(id);
        constexpr BlockPos at{1, 1, 3};
        const auto block = [&] { return f.server->block(DimensionId::overworld, at).value(); };
        const auto cost = [&] { return f.inv(alice).avatar->exhaustion; };
        f.step({place(at, blocks::stone()), PlayerBreak{alice, at, true, 37}});
        require(block() == blocks::stone() && cost() == 0, "a stale hand cannot mine or spend exhaustion");
        f.step({PlayerBreak{alice, at, true}, PlayerBreak{alice, at, true}});
        require(block().is_air() && cost() == 0.005f, "one bare-handed break, then air");
        const auto pick = item("minecraft:iron_pickaxe");
        f.step({SetPlayerSlot{alice, 36, pick}, place(at, blocks::stone()), PlayerBreak{alice, at, true, 36, true}});
        require(block().is_air() && cost() == 0.010f && f.inv(alice).slots[36] == pick,
                "mining still costs exhaustion when unbreaking spares the tool");
        f.step({PlayerMode{alice, 1}, place(at, blocks::stone()), PlayerBreak{alice, at, true}});
        require(block() == blocks::stone() && cost() == 0.010f, "stale survival action rejected");
        f.step({PlayerBreak{alice, at, false}});
        require(block().is_air() && cost() == 0.010f && f.inv(bob).avatar->exhaustion == 0,
                "creative mining is free and another player is unaffected");
        f.step({});
        require(cost() == 0.010f, "the next tick retains the fractional cost");
    }
}

CIRCUIT_TEST("player combat old visible effects and extended flags preserve replay and restore semantics") {
    for (const std::uint8_t flags : {0, 1, 2, 3}) {
        const PlayerEffect effect{alice, 1, 2, 500, bool(flags & 1), bool(flags & 2)};
        const TickInput input{1, {{1, effect}}};
        const std::uint8_t frozen[]{
            1,0,0,0,0,0,0,0, 1,0,0,0, 1,0,0,0,0,0,0,0, static_cast<std::uint8_t>(flags ? 56 : 52),0,
            1,0,0,0,0,0,0,0, 1,0,0,0,0,0,0,0, 1, 2,0,0,0, 244,1,0,0, flags};
        const auto bytes = std::as_bytes(std::span(frozen).first(sizeof(frozen) - !flags));
        require(std::ranges::equal(encode_tick_input(input), bytes) && decode_tick_input(bytes).value() == input &&
                !decode_tick_input(bytes, {}, true, true, true, false), "effect tag and flags");
        if (flags) {
            auto bad = encode_tick_input(input);
            bad.back() = std::byte{};
            require(!decode_tick_input(bad), "reject alternative encoding of 52");
            bad.back() = std::byte{4};
            require(!decode_tick_input(bad), "reject unknown flags");
        }
        for (auto id : {"java-1.21.4", "java-1.21.8"}) {
            Fight f(id);
            f.step({effect});
            f.step({});
            const auto level = f.inv(alice).avatar->living.effects.at(0).levels.at(0);
            require(level == effects::Level{2, 498, effect.ambient, !effect.hidden, !effect.hidden}, "restore effect flags");
        }
    }
}
} // namespace
