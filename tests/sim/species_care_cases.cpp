// SPDX-License-Identifier: AGPL-3.0-only
#include "species_scene.hpp"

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
} // namespace
