// SPDX-License-Identifier: AGPL-3.0-only
#include "species_scene.hpp"
#include <circuit/gameplay/living.hpp>

namespace {
using namespace circuit::test;
using namespace circuit::test::species;

// As in progress/interaction_items, the creature cannot move or think.
Entity& beside_player(WorldDump& state, EntityKind kind, bool hurt) {
    auto& pet = put(state, kind, {feet.x, feet.y, feet.z + 1.7}, 4411, true);
    pet.mob().silent = true;
    if (hurt) pet.mob().health = 2.f;
    return pet;
}

const Criterion* fact(const Scene& s, std::string_view trigger) {
    const auto facts = s.strict->criteria();
    require(std::ranges::equal(facts, s.oracle->criteria()), "both engines report the same actions");
    const auto it = std::ranges::find(facts, trigger, &Criterion::trigger);
    return it == facts.end() ? nullptr : &*it;
}

CIRCUIT_TEST("matching collar dye counts for a cat alone and leaves both pets standing") {
    for (const auto game : games) for (const auto kind : {EntityKind::cat, EntityKind::wolf})
        for (const bool hurt : {false, true}) {
            Scene s(game);
            auto state = s.with_player();
            auto& pet = beside_player(state, kind, hurt);
            if (kind == EntityKind::cat) pet.mob().edit_cat().profile.owner = visitor;
            else wildlife::as<wildlife::Wolf>(pet.mob().edit_equipped().profile).owner = visitor;
            const PlayerUseAnimal use{visitor, pet.id, 0, true};
            s.open(state);
            const ItemStack dye{items::red_dye, 4};
            const auto after = s.step({SetPlayerSlot{visitor, 36, dye}, use});
            require(after.players.front().slots[36] == dye, "no dye spent");
            const auto* action = fact(s, "minecraft:player_interacted_with_entity");
            const auto& body = after.overworld().entities.front().mob();
            if (kind == EntityKind::cat) {
                require(action && action->player == visitor && action->stack == dye, "the cat reports all four dyes");
                require(!body.cat().profile.sitting, "no order to sit");
            } else {
                require(!action, "the wolf ignores the dye");
                require(!wildlife::as<wildlife::Wolf>(body.equipped().profile).sitting, "no order to sit");
            }
            s.save(after);
        }
}

CIRCUIT_TEST("a fatal cookie credits the player who fed the parrot once") {
    for (const auto game : games) for (const auto& [owned, hurt] : {std::pair{false, false}, {true, false}, {true, true}}) {
        Scene s(game);
        auto state = s.with_player();
        auto& bird = beside_player(state, EntityKind::parrot, hurt);
        if (owned) wildlife::as<wildlife::Parrot>(bird.mob().edit_equipped().profile).owner = visitor;
        const PlayerUseAnimal use{visitor, bird.id, 0, true};
        s.open(state);
        const ItemStack cookies{items::cookie, 4};
        const auto after = s.step({SetPlayerSlot{visitor, 36, cookies}, use});
        require(!after.overworld().entities.front().mob().health &&
                after.players.front().slots[36] == ItemStack{items::cookie, 3}, "one cookie killed the bird");
        const auto* action = fact(s, "minecraft:player_interacted_with_entity");
        require(action && action->stack == cookies, "the interaction saw the full stack");
        const auto* kill = fact(s, "minecraft:player_killed_entity");
        require(kill && kill->player == visitor && kill->type == "minecraft:parrot", "the feeder gets the kill");
        s.save(after);
        const auto again = s.step({use});
        require(!fact(s, "minecraft:player_killed_entity") &&
                again.players.front().slots[36] == ItemStack{items::cookie, 3}, "no second kill during death");
    }
}

CIRCUIT_TEST("axolotl help caps the bonus and keeps stronger regeneration on top") {
    for (const auto game : games) for (const auto before : {effects::Level{0, 100}, {0, 2380}, {2, 100}, {0, INT32_MAX}}) {
        Scene s(game);
        s.step({place({56, 64, 10}, blocks::water_source()), place({56, 64, 11}, blocks::water_source())});
        auto state = s.with_player();
        auto& life = state.players.front().avatar->living;
        const auto regen = effects::id("regeneration").value();
        require(living::give(life, regen, before), "the helper already has regeneration");
        if (!before.amplifier && before.duration == 100)
            require(living::give(life, effects::id("mining_fatigue").value(), {1, 2000}), "mining fatigue");
        // Start between the fatal hit and the hunter's turn (progress/event_facts).
        auto& fish = put(state, EntityKind::tropical_fish, {56.5, 64., 11.5}, 4411, true);
        fish.fish().health = 0;
        require(fish.set_animal_attacker({.owner = visitor, .player = true, .mob = true,
                                         .live_769 = s.bundle.protocol == 769}), "the player just killed the fish");
        const auto prey = fish.uuid;
        put(state, EntityKind::axolotl, {56.5, 64., 10.5}).mob().victim = prey;
        s.save(state);
        const auto after = s.step();
        const auto& active = after.players.front().avatar->living.effects;
        require(active.size() == 1 && active.front().id == regen, "only regeneration remains");
        const auto& levels = active.front().levels;
        require(levels.front().amplifier == before.amplifier, "keep the stronger level");
        if (before.amplifier)
            require(levels.size() == 2 && !levels.back().amplifier &&
                    levels.back().duration == levels.front().duration + 100, "a longer hidden level");
        else {
            const int expected = before.duration == INT32_MAX ? INT32_MAX : before.duration == 2380 ? 2400 : 200;
            require(levels.front().duration >= expected - 1 && levels.front().duration <= expected,
                    "extend by five seconds up to two minutes without shortening an existing effect");
        }
        s.save(after);
    }
}

CIRCUIT_TEST("wild wolves take beef and a panda takes a second bamboo") {
    for (const auto game : games) for (auto food : {items::beef, items::cooked_beef, items::bamboo}) {
        Scene s(game);
        auto state = s.with_player();
        const bool panda = food == items::bamboo;
        const auto kind = panda ? EntityKind::panda : EntityKind::wolf;
        const PlayerUseAnimal use{visitor, beside_player(state, kind, false).id, 0, true};
        state.players.front().slots[36] = {food, 4};
        s.open(state);
        for (std::uint8_t count = 4; count > (panda ? 2 : 3); --count) {
            const auto after = s.step({use});
            const auto* action = fact(s, "minecraft:player_interacted_with_entity");
            require(action && action->stack == ItemStack{food, count}, "the click records the stack before feeding");
            require(after.players.front().slots[36] == ItemStack{food, static_cast<std::uint8_t>(count - 1)},
                    "one serving per click");
            s.save(after);
        }
    }
}

CIRCUIT_TEST("an allay keeps its dance through a checkpoint and can be saved after a column return") {
    for (const auto game : games) {
        Scene s(game);
        auto state = s.strict->dump();
        auto& allay = put(state, EntityKind::allay, feet);
        const auto id = allay.id;
        const auto uuid = allay.uuid;
        allay.tick_count = 5;
        auto& dance = allay.mob().edit_equipped();
        dance.dancing = true;
        dance.music = BlockPos{56, 64, 9};
        s.save(state);
        const auto playing = s.step();
        const auto& kept = playing.overworld().entities.front().mob().equipped();
        require(kept.dancing && kept.music == dance.music, "checkpoint recovery keeps the dance and its source");
        s.step({RemoveTicket{11}});
        for (int i = 0; i < 3; ++i) s.step();
        s.step({ticket(12, {3, 0}, 1)});
        for (int i = 0; i < 3; ++i) state = s.step();
        require(state.overworld().entities.size() == 1, "one returning allay");
        const auto& back = state.overworld().entities.front();
        require(!back.returns && back.id != id && back.uuid == uuid, "the same allay with a new running id");
        const auto& stopped = back.mob().equipped();
        require(!stopped.dancing && !stopped.music, "no jukebox attached to a stopped dance");
        s.save(state);
    }
}

CIRCUIT_TEST("wolf armor reports two repairs, a spare scute and a release-specific shearing event") {
    for (const auto game : games) {
        Scene s(game);
        auto state = s.with_player();
        auto& pet = beside_player(state, EntityKind::wolf, false);
        auto& p = pet.mob().edit_equipped().profile;
        auto& wolf = wildlife::as<wildlife::Wolf>(p);
        wolf.owner = visitor;
        wolf.sitting = true;
        p.at(GearSlot::body) = {items::wolf_armor, 1, 12};
        const PlayerUseAnimal use{visitor, pet.id, 0, true};
        state.players.front().slots[36] = {items::armadillo_scute, 8};
        s.open(state);
        // progress/event_facts, "mend wolf armor in two steps".
        for (int click = 1; click <= 3; ++click) {
            const auto held = state.players.front().slots[36];
            state = s.step({use});
            const auto* action = fact(s, "minecraft:player_interacted_with_entity");
            const auto& armor = state.overworld().entities.front().mob().equipped().profile.at(GearSlot::body);
            require(armor.item == items::wolf_armor && (armor.damage == 0) == (click >= 2), "whole on the second use");
            require(action && action->gear && *action->gear == Criterion::Gear{{"body", armor}},
                    "the interaction sees the armor after repair");
            require(action->stack == (click == 3 ? ItemStack{} : held) &&
                    state.players.front().slots[36].count == (click == 1 ? 7 : 6), "only repairs use scutes");
            s.save(state);
        }
        // progress/interaction_items, "shears on wolf armor with damage 0".
        const ItemStack shears{items::shears, 1};
        const auto bare = s.step({SetPlayerSlot{visitor, 36, shears}, use});
        const auto* action = fact(s, "minecraft:player_interacted_with_entity");
        const auto* cut = fact(s, "minecraft:player_sheared_equipment");
        require(action && action->stack == shears && action->gear && action->gear->empty(), "the armor came off");
        require(bool(cut) == (s.bundle.protocol == 772), "only 1.21.8 reports sheared equipment");
        s.save(bare);
    }
}
} // namespace
