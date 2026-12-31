// SPDX-License-Identifier: AGPL-3.0-only
#include "species_scene.hpp"
#include "../../src/gameplay/boat.hpp"
#include "../../src/gameplay/mount.hpp"

namespace circuit::test::species {

CIRCUIT_TEST("four happy ghast riders survive a checkpoint and the next driver takes over after a death") {
    namespace mounts = gameplay::detail::mounts;
    Scene scene(games[1]);
    constexpr std::array players{visitor, PlayerKey{17, 21}, PlayerKey{17, 22}, PlayerKey{17, 23}, PlayerKey{17, 24}};
    std::vector<CommandBody> setup{SetDifficulty{0}};
    for (auto key : players) {
        setup.push_back(PlayerPresence{key, feet});
        setup.push_back(PlayerMode{key, 0});
    }
    auto state = scene.step(std::move(setup));
    const Vec3 start{61.5, 64., 8.5}, across{65.5, 65., 8.5};
    const auto id = put(state, EntityKind::happy_ghast, start, 4411, true).id;
    scene.open(state);
    const auto click = [&](PlayerKey key) { return PlayerUseAnimal{key, id, 0, true}; };
    const auto move = [&](PlayerKey key) { return PlayerMount{key, id, PlayerMount::Action::move, 0, across}; };
    const auto check = [&](mounts::Riders seats, Vec3 position) {
        const auto* body = entity_in(state, id);
        require(body && body->position == position && mounts::passengers(*body) == seats &&
                mounts::equipped(*body, 1) == ItemStack{items::red_harness, 1}, "ordered seats and harness");
        require(gameplay::detail::boats::valid_links(state), "passengers agree with the mount");
        for (const auto& p : state.players)
            require(p.avatar && p.avatar->vehicle == (std::ranges::contains(seats, p.player) ? id : EntityId{}),
                    "only seated players have a vehicle");
        scene.save(state);
    };
    std::vector<CommandBody> aboard{SetPlayerSlot{visitor, hotbar_first, {items::red_harness, 1}}, click(visitor)};
    for (auto key : players) aboard.push_back(click(key));
    state = scene.step(std::move(aboard));
    check({visitor, players[1], players[2], players[3]}, start);
    state = scene.step({move(players[1])});
    check({visitor, players[1], players[2], players[3]}, start);

    StoredPlacement kill{{1, 64, 1}, {1, 64, 1}, 0, false, {}, {}};
    kill.return_only = true;
    kill.operation = DamageAction{{{}, visitor.hi, visitor.lo, level}, 1000.f, "minecraft:generic_kill"};
    state = scene.step({kill});
    require(state.players.front().avatar->living.dead, "the driver died");
    check({players[1], players[2], players[3], {}}, start);
    state = scene.step({click(players[4]), move(players[1])});
    check({players[1], players[2], players[3], players[4]}, across);
}

} // namespace circuit::test::species
