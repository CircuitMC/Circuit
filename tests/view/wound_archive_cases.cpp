// SPDX-License-Identifier: AGPL-3.0-only
#include "../sim/species_scene.hpp"
#include "../../src/server/anvil_animals.hpp"
#include "../../src/server/anvil_fish.hpp"

namespace {
using namespace circuit::test;
using namespace circuit::test::species;
using circuit::protocol::nbt::Tag;
using circuit::protocol::nbt::TagType;
namespace anvil = circuit::server::anvil;

// Supply the common region fields that surround the living record.
Tag header(const Entity& body, const VersionBundle& bundle) {
    const auto vector = [](Vec3 v) {
        auto list = Tag::list(TagType::double_);
        for (const auto n : {v.x, v.y, v.z}) list.push(Tag::double_(n));
        return list;
    };
    auto out = Tag::compound();
    out.set("id", Tag::string(std::string(entity_kind_name(body.kind))));
    out.set("UUID", anvil::livestock::cause({body.uuid.high, body.uuid.low}));
    out.set("Pos", vector(body.position));
    out.set("Motion", vector(body.velocity));
    out.set("OnGround", Tag::boolean(body.on_ground));
    if (bundle.protocol == 769) out.set("FallDistance", Tag::float_(static_cast<float>(body.fall_distance)));
    else out.set("fall_distance", Tag::double_(body.fall_distance));
    return out;
}

CIRCUIT_TEST("Anvil keeps a fish's fire resistance and hidden level alongside its wound display") {
    for (const auto game : games) {
        Scene scene(game);
        auto state = scene.step();
        auto& body = put(state, EntityKind::cod, feet, 42, true);
        body.fish().restored_hurt = 6;
        body.fish().health = 1.5f;
        require(body.set_splash_effects({{effects::id("fire_resistance").value(), {{1, 40}, {0, 100}}}}), "two levels");
        scene.save(state);
        require(!anvil::fish::fault(body, scene.bundle, level), "supported cod");
        auto tag = header(body, scene.bundle);
        anvil::fish::write(tag, body, scene.bundle);
        std::string_view reason;
        const auto loaded = anvil::fish::read(tag, body.kind, body.uuid, body.id, {3, 0}, scene.bundle, level, reason);
        require(loaded.has_value(), reason);
        require(loaded->animal_effects() == body.animal_effects() && loaded->fish().restored_hurt == 6 &&
                loaded->fish().health == 1.5f, "the fish keeps its protection and health");
        body = *loaded;
        scene.save(state);
    }
}
} // namespace
