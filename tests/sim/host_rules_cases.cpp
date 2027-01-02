// SPDX-License-Identifier: AGPL-3.0-only
// What an operator sets for the whole world in server.properties.
#include "saved_fixture.hpp"
#include "transit.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/gameplay/damage.hpp>

namespace circuit::test {
namespace {
using namespace circuit::test::saved;
constexpr auto top = DimensionId::overworld;
constexpr PlayerKey alice{1, 5}, bob{1, 6};

const PlayerAvatar& body(const WorldDump& state, PlayerKey key) {
    const auto it = std::ranges::find(state.players, key, &PlayerInventory::player);
    require(it != state.players.end() && it->avatar.has_value(), "the player exists");
    return *it->avatar;
}
SetHostRules rules(HostRules r) { return {r}; }
// Alice at one end, Bob two blocks away, on a stone floor.
std::vector<CommandBody> duel() {
    std::vector<CommandBody> out{SetGameRule{"randomTickSpeed", 0}, SetDifficulty{2}};
    for (int x = 2; x <= 13; ++x) for (int z = 2; z <= 13; ++z) out.push_back(place({x, 63, z}, blocks::stone()));
    for (auto [key, z] : {std::pair{alice, 4.5}, std::pair{bob, 6.5}}) {
        out.push_back(PlayerPresence{key, {8.5, 64, z}});
        out.push_back(PlayerMode{key, 0});
    }
    return out;
}

CIRCUIT_TEST("without pvp a player's blow changes nothing on another player") {
    for (auto game : games) for (const bool pvp : {true, false}) {
        Host w(game, top);
        w.saved_step(duel());
        w.saved_step({rules({.pvp = pvp})});
        const auto after = w.saved_step({PlayerAttack{alice, bob, 100}});
        require((body(after, bob).living.health < 20) == pvp, "the wound follows the setting");
        if (!pvp) require(of_kind(w.strict->events(), TraceKind::player_hurt).empty(), "and nobody is pushed");
        const auto hurt = w.saved_step({PlayerHurt{bob, 4, static_cast<std::uint8_t>(Harm::magic)}});
        require(body(hurt, bob).living.health < body(after, bob).living.health || pvp, "other harm still counts");
    }
}

CIRCUIT_TEST("a closed Nether keeps players and entities at their portal until it opens") {
    using namespace circuit::test::transit;
    for (auto game : games) {
        Transit w(game);
        constexpr Opening door{{8, 64, 8}, Direction::east, 2, 3};
        w.advance(w.admit({SetHostRules{{.nether = false}}, SetGameRule{"playersNetherPortalDefaultDelay", 2}}));
        ignite(w, surface, door, 2);
        ignite(w, lower, {{1, 64, 1}, Direction::east, 2, 3}, 3);
        w.advance(w.admit({PlayerPresence{alice, {8.9, 64, 8.5}}, PlayerMode{alice, 0},
                           SpawnItem{{9.1, 64.2, 8.5}, {}, {items::coal, 2}, 17, 84}}));
        for (int i = 0; i < 30; ++i) w.advance({});
        auto state = w.strict->dump();
        require(body(state, alice).dimension == surface && state.level(surface).entities.size() == 1, "nobody leaves");
        // The attempt costs the cooldown of a trip, and it lasts while they stay (travel/shut).
        require(!body(state, alice).portal.charge && body(state, alice).portal.cooldown == 10, "the player waits again");
        require(state.level(surface).entities.front().item().portal.cooldown == 300, "and so does the item");
        w.advance(w.admit({SetHostRules{}, PlayerPresence{alice, {5.5, 64, 12.5}}}));
        for (int i = 0; i < 12; ++i) w.advance({});
        state = w.strict->dump();
        state.level(surface).entities.front().item().portal.cooldown = 0;
        w.open(state);
        w.advance(w.admit({PlayerPresence{alice, {8.9, 64, 8.5}}}));
        for (int i = 0; i < 6; ++i) w.advance({});
        state = w.strict->dump();
        require(body(state, alice).dimension == lower && state.level(surface).entities.empty(), "the portal opens again");
    }
}

CIRCUIT_TEST("a Nether portal lets nobody out beyond the largest world size") {
    using gameplay::detail::PortalSearch;
    const PortalSearch into(DimensionId::the_nether, {1600.9, 64, -1600.9}, 50);
    require(into.target() == BlockPos{49, 64, -50}, "one below the bound on the positive side");
    const PortalSearch out(DimensionId::overworld, {5.5, 64, -100}, 50);
    require(out.target() == BlockPos{44, 64, -50}, "each axis on its own");
    require(PortalSearch(DimensionId::overworld, {5.5, 64, -100}).target() == BlockPos{44, 64, -800}, "no bound by default");
}

CIRCUIT_TEST("the limit of chained neighbor updates cuts one change short") {
    for (auto game : games) {
        const auto power = [&](std::int32_t limit) {
            Host w(game, top);
            std::vector<CommandBody> line{rules({.chain = limit})};
            for (int z = 2; z <= 14; ++z) line.push_back(place({4, 63, z}, blocks::stone()));
            for (int z = 2; z <= 14; ++z) line.push_back(place({4, 64, z}, blocks::wire()));
            w.saved_step(std::move(line));
            const auto state = w.step({place({4, 64, 1}, blocks::redstone_block())});
            const bool cut = !of_kind(w.strict->trace(), TraceKind::chain_truncated).empty();
            require(cut == (limit == 3), "only the small limit is reached");
            return static_cast<int>(state_at(state, {4, 64, 4}, top).level());
        };
        require(power(3) == 0, "two blocks from the source it stays dark, as recorded");
        require(power(-1) == 13 && power(HostRules::default_chain) == 13, "without a limit and with the usual one");
    }
}

CIRCUIT_TEST("a line of redstone keeps the recorded powers when small limits cut its updates short") {
    // The powers at 0, 1, 6 and 12 blocks after the source came and went.
    using Powers = std::array<int, 4>;
    for (auto game : games)
        for (const auto& [limit, expected] : {std::pair{0, Powers{}}, {1, Powers{}}, {2, Powers{}}, {14, Powers{11, 12, 0, 0}}, {-5, Powers{}}}) {
            Host w(game, top);
            std::vector<CommandBody> line;
            for (int z = 2; z <= 14; ++z) line.push_back(place({4, 63, z}, blocks::stone()));
            for (int z = 2; z <= 14; ++z) line.push_back(place({4, 64, z}, blocks::wire()));
            w.saved_step(std::move(line));
            w.saved_step({rules({.chain = limit})});
            w.saved_step({place({4, 64, 1}, blocks::redstone_block())});
            for (int i = 0; i < 9; ++i) w.step();
            auto state = w.saved_step({place({4, 64, 1}, blocks::air())});
            for (int i = 0; i < 9; ++i) state = w.step();
            Powers seen;
            for (int i = 0; const int z : {2, 3, 8, 14})
                seen[static_cast<std::size_t>(i++)] = static_cast<int>(state_at(state, {4, 64, z}, top).level());
            require(seen == expected, std::format("limit {}: {} {} {} {}", limit, seen[0], seen[1], seen[2], seen[3]));
        }
}

CIRCUIT_TEST("a hardcore world stays hard and returns the dead as spectators") {
    for (auto game : games) {
        Host w(game, top);
        w.saved_step(duel());
        auto state = w.saved_step({rules({.hardcore = true})});
        require(state.difficulty == 3, "hard at once");
        state = w.saved_step({SetDifficulty{0}});
        require(state.difficulty == 3, "no command changes it");
        w.saved_step({PlayerHurt{bob, 1000, static_cast<std::uint8_t>(Harm::kill)}});
        state = w.saved_step({PlayerRespawn{bob, {8.5, 64, 6.5}}});
        require(body(state, bob).game_mode == 3 && !body(state, bob).living.dead && body(state, alice).game_mode == 0, "spectator");
        state = w.saved_step({rules({})});
        state = w.saved_step({SetDifficulty{0}});
        require(state.difficulty == 0, "an ordinary world again");
    }
}

CIRCUIT_TEST("a bucket near the spawn is judged by the block in view, not by the cell it fills") {
    // Recorded with a radius of 4: a face at the edge, seen from either side.
    for (auto game : games) for (const auto item : {items::water_bucket, items::lava_bucket}) {
        for (const bool inside : {false, true}) {
            Host w(game, top);
            const BlockPos wall{inside ? 4 : 5, 65, 8}, cell{inside ? 5 : 4, 65, 8};
            const Vec3 feet{inside ? 7.5 : 2.5, 64, 8.5};
            std::vector<CommandBody> scene{SetGameRule{"randomTickSpeed", 0}, place(wall, blocks::stone()), PlayerPresence{bob, feet},
                                           PlayerMode{bob, 0}, SetPlayerSlot{bob, 36, {item, 1}}};
            for (int x = 1; x <= 9; ++x) scene.push_back(place({x, 63, 8}, blocks::stone()));
            w.saved_step(std::move(scene));
            PlayerUseItem use{bob, 36, {feet.x, 65.62, feet.z}, inside ? 90.f : -90.f, 0, 4.5, true, {}, true};
            use.guard = SpawnGuard{0, 8, 4};
            const auto after = w.step({use});
            require(w.strict->block(top, cell)->is_air() == inside, "the wall in view decides");
            require((w.refused() == 1) == inside, "only the wall inside refuses");
            w.save(after);
            require((after.players.front().slots[36].item == item) == inside, "a refusal keeps the bucket full");
        }
    }
}

CIRCUIT_TEST("the rules of the operator have one record and reject what no server uses") {
    TickInput tick{1, {{1, SetHostRules{{.hardcore = true, .pvp = false, .nether = false, .size = 50, .chain = -1}}, top}}};
    const auto bytes = encode_tick_input(tick);
    require(decode_tick_input(bytes) == tick, "round trip");
    tick.commands.front().body = SetHostRules{{.size = 0}};
    require(!encode_tick_input(tick, {}), "no world is smaller than one block");
    tick.commands.front().body = SetHostRules{{.size = HostRules::max_size + 1}};
    require(!encode_tick_input(tick, {}), "nor larger than the largest");
    tick.commands.front() = {1, SetHostRules{}, DimensionId::the_end};
    require(!encode_tick_input(tick, {}), "a setting of the whole world");
    PlayerUseItem use{bob, 36, {.5, 65.62, .5}, 0, 90, 4.5, true, {}, true, true};
    use.guard = SpawnGuard{-7, 8, 16};
    tick.commands.front() = {1, use, top};
    require(decode_tick_input(encode_tick_input(tick)) == tick, "a guarded use shares the tag");
    for (auto change : {+[](PlayerUseItem& u) { u.guard->radius = 0; }, +[](PlayerUseItem& u) { u.trace_view = u.fish_bucket = false; },
                        +[](PlayerUseItem& u) { u.fish_bucket = false; u.extra = true; }}) {
        auto wrong = use;
        change(wrong);
        tick.commands.front().body = wrong;
        require(!encode_tick_input(tick, {}), "no square, no view or worn equipment");
    }
    require(!Host("java-1.21.8", top, player_rules).strict->dump().host_rules.hardcore, "older rule sets keep their state");
}
} // namespace
} // namespace circuit::test
