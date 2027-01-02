// SPDX-License-Identifier: AGPL-3.0-only
// Bases and modifiers that commands give to players (survival/attributes_kept,
// commands/talk_attributes).
#include "player_court.hpp"

namespace {
using namespace circuit::test;
using namespace circuit::test::court;

CIRCUIT_TEST("attribute commands change a player's bases and modifiers as recorded and a save keeps them") {
    using enum OperationFault;
    using attributes::Attribute;
    for (auto game : games) {
        Court c(game);
        require(digest(c.strict->dump()) == digest(c.strict->dump()) && !c.living().keeps_attributes(), "nothing to store");
        require(c.base(Key::max_health, 7.5) == none && c.value(Attribute::max_health) == 7.5 && c.living().health == 7.5f,
                "a lower maximum cuts at once");
        require(c.add(Key::max_health, "ev:x", 2) == none && c.add(Key::max_health, "ev:x", 3) == modifier_present &&
                c.add(Key::max_health, "minecraft:y", .5, AttributeOperation::add_multiplied_base) == none &&
                c.add(Key::max_health, "ev:z", -.25, AttributeOperation::add_multiplied_total) == none &&
                c.value(Attribute::max_health) == 10.6875 && c.living().health == 7.5f, "the three operations in their order");
        require(c.remove(Key::max_health, "ev:x") == none && c.remove(Key::max_health, "ev:x") == modifier_none, "once");
        require(c.remove(Key::max_health, "minecraft:y") == none && c.remove(Key::max_health, "ev:z") == none &&
                c.reset(Key::max_health) == none && c.reset(Key::max_health) == none && c.value(Attribute::max_health) == 20,
                "a reset always succeeds");
        require(c.base(Key::max_health, 1000000) == none && c.value(Attribute::max_health) == 1024 &&
                c.base(Key::max_health, -5) == none && c.value(Attribute::max_health) == 1 && c.living().health == 1,
                "any base, and a value within the range");
        require(c.reset(Key::max_health) == none, "back");
        // What players lack, and who is not there.
        for (auto key : {Key::flying_speed, Key::follow_range, Key::spawn_reinforcements, Key::tempt_range})
            require(c.base(key, 1) == attribute_none && c.add(key, "ev:x", 1) == attribute_none, "not an attribute of players");
        require(c.base(Key::camera_distance, 8) == (c.bundle.protocol == 772 ? none : attribute_none), "newer release");
        require(c.write({{{}, 5, 5, level}, Key::armor, Write::base_set, 1}) == missing &&
                c.write({{{4711}, 5, 5, level}, Key::armor, Write::base_set, 1}) == missing, "nobody");
        // The list is bounded.
        for (std::size_t i = 0; i < SavedAttributes::max_modifiers; ++i)
            require(c.add(Key::luck, "t:" + std::to_string(i), 1) == none, "up to the limit");
        require(c.add(Key::luck, "t:more", 1) == full && c.value(Attribute::luck) == double(SavedAttributes::max_modifiers), "no further");
    }
}

CIRCUIT_TEST("a death keeps the bases of a player and ends the modifiers") {
    using attributes::Attribute;
    for (auto game : games) for (const bool keep : {false, true}) {
        Court c(game);
        c.step({SetGameRule{"keepInventory", keep}});
        c.base(Key::max_health, 30);
        c.base(Key::scale, 1.5);
        c.add(Key::max_health, "ev:x", 4);
        c.add(Key::attack_damage, "ev:y", 3);
        // A restart changes nothing.
        const auto before = c.strict->dump();
        c.open(before);
        require(c.strict->dump() == before && c.value(Attribute::max_health) == 34, "restored");
        StoredPlacement kill{{8, 64, 8}, {8, 64, 8}, 0, false, {}, {}};
        kill.return_only = true;
        kill.operation = DamageAction{Court::person(), 1000.f, "minecraft:generic_kill"};
        c.step({kill});
        require(c.living().dead, "dead");
        c.step({PlayerRespawn{subject, feet}});
        const auto life = c.living();
        require(!life.dead && life.health == 30 && c.value(Attribute::max_health) == 30 && c.value(Attribute::scale) == 1.5 &&
                c.value(Attribute::attack_damage) == 1, "recorded after a respawn");
    }
}

CIRCUIT_TEST("an effect takes the place of a command's modifier with its id") {
    using attributes::Attribute;
    for (auto game : games) {
        Court c(game);
        const auto usual = c.value(Attribute::movement_speed);
        c.add(Key::movement_speed, "minecraft:effect.speed", 1);
        require(c.value(Attribute::movement_speed) == usual + 1, "the command's");
        c.step({PlayerEffect{subject, 0, 1, 600}});
        require(std::abs(c.value(Attribute::movement_speed) - usual * 1.4) < 1e-6, "the effect's");
        c.step({PlayerEffect{subject, 0, 0, 0}});
        require(c.value(Attribute::movement_speed) == usual, "both are gone");
    }
}

// commands/talk_attributes and survival/attribute_table.
CIRCUIT_TEST("attribute commands change the bases and modifiers of creatures") {
    using enum OperationFault;
    for (auto game : games) for (const std::string_view kind : {"cow", "zombie", "slime", "cod", "endermite", "armor_stand", "horse"}) {
        Court c(game);
        c.step({SetDifficulty{2}});
        const auto name = std::string(kind);
        const auto creature = [&]() -> std::optional<Entity> {
            const auto state = c.strict->dump();
            for (const auto& e : state.overworld().entities)
                if (Court::name_of(e.kind) == kind) return e;
            return {};
        };
        const auto first = c.birth(kind, {6.5, 64, 6.5});
        const BoundActor target{first.id, first.uuid.high, first.uuid.low, level};
        const auto health = [&] { return creature()->maximum_health(); };
        const auto usual = health();
        const auto fault = c.write({target, Key::max_health, Write::base_set, 2.5});
        require(fault == none && health() == 2.5f, std::format("{} has the base: {}, {}", name, static_cast<int>(fault), health()));
        require(c.write({target, Key::max_health, Write::modifier_add, 2, "ev:x", AttributeOperation::add_value}) == none &&
                health() == 4.5f, name + " has the modifier");
        require(c.write({target, Key::max_health, Write::modifier_add, 3, "ev:x", AttributeOperation::add_value}) == modifier_present, name);
        c.open(c.strict->dump());
        c.step();
        require(health() == 4.5f, name + " keeps both");
        require(c.write({target, Key::max_health, Write::modifier_remove, 0, "ev:x"}) == none &&
                c.write({target, Key::max_health, Write::modifier_remove, 0, "ev:x"}) == modifier_none &&
                c.write({target, Key::max_health, Write::base_reset}) == none && health() == usual, name + " is as before");
        require(c.write({target, Key::luck, Write::base_set, 1}) == attribute_none, name + " has no luck");
        const auto tempted = c.write({target, Key::tempt_range, Write::base_set, 1});
        require(tempted == (kind == "cow" || kind == "horse" ? none : attribute_none), std::format("{}: {}", name, static_cast<int>(tempted)));
    }
    Court c(games[0]);
    c.step({SummonEntity{"minecraft:snowball", {6.5, 70, 6.5}, {}}});
    const auto ball = c.strict->dump().overworld().entities.front();
    require(c.write({BoundActor{ball.id, ball.uuid.high, ball.uuid.low, level}, Key::scale, Write::base_set, 1}) == attribute_entity, "not alive");
}
} // namespace
