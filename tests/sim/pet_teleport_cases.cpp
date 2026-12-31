// SPDX-License-Identifier: AGPL-3.0-only
// A pet that teleports to its owner changes its column like one that walks.
#include "species_scene.hpp"

namespace {
using namespace circuit::test;
using namespace circuit::test::species;

const Entity& pet_in(const WorldDump& state, EntityKind kind) {
    const auto& all = state.overworld().entities;
    const auto it = std::ranges::find(all, kind, &Entity::kind);
    require(it != all.end(), "the pet is there");
    return *it;
}

double apart(const Entity& pet) { return std::hypot(pet.position.x - feet.x, pet.position.z - feet.z); }

void tame(Entity& pet) {
    if (pet.kind == EntityKind::cat) pet.mob().edit_cat().profile.owner = visitor;
    else if (auto& profile = pet.mob().edit_equipped().profile; pet.kind == EntityKind::wolf)
        wildlife::as<wildlife::Wolf>(profile).owner = visitor;
    else wildlife::as<wildlife::Parrot>(profile).owner = visitor;
}

CIRCUIT_TEST("a pet that teleports into another column can be saved, walks on and may perch") {
    for (const auto game : games) for (const auto kind : {EntityKind::cat, EntityKind::wolf, EntityKind::parrot})
        for (const double side : {-1., 1.}) for (const std::int64_t seed : {4411, 77}) {
            Scene s(game, 4);
            std::vector<CommandBody> floor;
            for (int x = 52; x <= 60; ++x) for (int z = 4; z <= 12; ++z) floor.push_back(place({x, 63, z}, blocks::stone()));
            s.step(std::move(floor));
            auto state = s.with_player();
            tame(put(state, kind, {feet.x + side * 24., feet.y, feet.z}, seed));
            s.open(state);
            int turns{};
            while (apart(pet_in(state, kind)) > 12.) {
                state = s.step();
                require(++turns < 60, std::format("a {} follows its owner", entity_kind_name(kind)));
            }
            // The engines run on without a restart, which would sort the
            // columns again, and every state must still open.
            bool perched{};
            for (int i = 0; i < 260 && !perched; ++i) {
                state = s.step();
                perched = state.players.front().shoulder_mask != 0;
                if (i % 20 && !perched) continue;
                const disk::Checkpoint c{std::string(s.bundle.id), std::string(portal_rules), 41, state, {}};
                const auto back = disk::decode_checkpoint(disk::encode_checkpoint(c));
                require(back && *back == c, back ? "another state" : back.error());
            }
            if (kind == EntityKind::parrot)
                require(perched && state.overworld().entities.empty(), "the bird is on the shoulder and nowhere else");
        }
}
} // namespace
