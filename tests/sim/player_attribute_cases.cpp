// SPDX-License-Identifier: AGPL-3.0-only
// Bases and modifiers that commands give to players (survival/attributes_kept,
// commands/talk_attributes).
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/operation_fault.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/checkpoint.hpp>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
namespace disk = circuit::storage;
using circuit::gameplay::OperationFault;
using Write = SetAttribute::Write;
using Key = AttributeKey;
constexpr PlayerKey player{17, 20};
constexpr Vec3 feet{8.5, 64., 8.5};
constexpr auto level = DimensionId::overworld;
constexpr std::array games{"java-1.21.4", "java-1.21.8"};

struct Court {
    const VersionBundle& bundle;
    rt::EngineOptions options;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;
    bool present{true};

    explicit Court(std::string_view game) : bundle(**BundleRegistry::select_for_replay(game, portal_rules)) {
        WorldDump seed;
        seed.entity_namespace = circuit::entity::Uuid{161, 83};
        seed.next_entity_id = 1;
        open(seed);
        std::vector<CommandBody> floor{ticket(11, {0, 0}, 2), SetGameRule{"randomTickSpeed", 0},
                                       SetGameRule{"naturalRegeneration", 0}};
        for (int x = 4; x < 12; ++x) for (int z = 4; z < 12; ++z) floor.push_back(place({x, 63, z}, blocks::stone()));
        floor.push_back(PlayerPresence{player, feet});
        floor.push_back(PlayerMode{player, 0});
        step(std::move(floor));
    }
    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 41, options, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, options, &state);
        require(strict->dump() == oracle->dump(), "same restart");
    }
    WorldDump step(std::vector<CommandBody> input = {}) {
        const auto actions = admit(std::move(input));
        strict->advance(actions);
        oracle->advance(actions);
        const auto state = strict->dump();
        const auto reference = oracle->dump();
        require(state == reference && digest(state) == digest(reference) && strict->trace() == oracle->trace() &&
                std::ranges::equal(strict->placement_updates(), oracle->placement_updates()), "both engines agree");
        const disk::Checkpoint saved{std::string(bundle.id), std::string(portal_rules), 41, state, {}};
        const auto back = disk::decode_checkpoint(disk::encode_checkpoint(saved));
        require(back.has_value(), back ? "" : "unreadable checkpoint: " + back.error());
        require(*back == saved && digest(back->state) == digest(state), "the checkpoint keeps the whole state");
        return state;
    }
    // What the command reports, or why it refuses.
    OperationFault write(SetAttribute op, std::int32_t value = 1) {
        StoredPlacement body{{8, 64, 8}, {8, 64, 8}, 0, false, {}, {}};
        body.return_only = true;
        body.operation = std::move(op);
        step({std::move(body)});
        const auto& result = strict->placement_updates().back().result;
        require(result.operation.has_value(), "an answer");
        const auto fault = static_cast<OperationFault>(result.operation->fault);
        require(result.value(true) == (fault == OperationFault::none) && (fault != OperationFault::none || result.value(false) == value),
                "the stored result");
        return fault;
    }
    OperationFault base(Key key, double amount) { return write({person(), key, Write::base_set, amount}); }
    OperationFault reset(Key key) { return write({person(), key, Write::base_reset}); }
    OperationFault add(Key key, std::string id, double amount, AttributeOperation how = AttributeOperation::add_value) {
        return write({person(), key, Write::modifier_add, amount, std::move(id), how});
    }
    OperationFault remove(Key key, std::string id) { return write({person(), key, Write::modifier_remove, 0, std::move(id)}); }
    static BoundActor person() { return {{}, player.hi, player.lo, level}; }

    PlayerInventory inventory() const { return *strict->player(player); }
    const LivingState living() const { return inventory().avatar->living; }
    double value(attributes::Attribute a) const {
        return attributes::value(player::attributes(inventory(), nullptr)[static_cast<std::size_t>(a)]);
    }
};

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
        c.step({PlayerRespawn{player, feet}});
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
        c.step({PlayerEffect{player, 0, 1, 600}});
        require(std::abs(c.value(Attribute::movement_speed) - usual * 1.4) < 1e-6, "the effect's");
        c.step({PlayerEffect{player, 0, 0, 0}});
        require(c.value(Attribute::movement_speed) == usual, "both are gone");
    }
}

// commands/talk_attributes and survival/attribute_table.
CIRCUIT_TEST("attribute commands change the bases and modifiers of creatures") {
    using enum OperationFault;
    for (auto game : games) for (const std::string_view kind : {"cow", "zombie", "slime", "cod", "endermite", "armor_stand", "horse"}) {
        Court c(game);
        c.step({SetDifficulty{2}});
        SummonEntity born{"minecraft:" + std::string(kind), {6.5, 64, 6.5}, {}};
        c.step({born});
        const auto name = std::string(kind);
        const auto creature = [&]() -> std::optional<Entity> {
            const auto state = c.strict->dump();
            for (const auto& e : state.overworld().entities)
                if (entity_type_name(e.kind, 0) == kind) return e;
            return {};
        };
        const auto first = creature();
        require(first.has_value(), name + " is there");
        const BoundActor target{first->id, first->uuid.high, first->uuid.low, level};
        const auto health = [&] { return creature()->maximum_health(); };
        const auto usual = health();
        require(c.write({target, Key::max_health, Write::base_set, 2.5}) == none && health() == 2.5f, name + " has the base");
        require(c.write({target, Key::max_health, Write::modifier_add, 2, "ev:x", AttributeOperation::add_value}) == none &&
                health() == 4.5f, name + " has the modifier");
        require(c.write({target, Key::max_health, Write::modifier_add, 3, "ev:x", AttributeOperation::add_value}) == modifier_present, name);
        c.open(c.strict->dump());
        c.step();
        require(health() == 4.5f, name + " keeps both");
        require(c.write({target, Key::max_health, Write::modifier_remove, 0, "ev:x"}) == none &&
                c.write({target, Key::max_health, Write::modifier_remove, 0, "ev:x"}) == modifier_none &&
                c.write({target, Key::max_health, Write::base_reset}) == none && health() == usual, name + " is as before");
        require(c.write({target, Key::luck, Write::base_set, 1}) == attribute_none &&
                c.write({target, Key::tempt_range, Write::base_set, 1}) == (kind == "cow" || kind == "horse" ? none : attribute_none), name);
    }
    Court c(games[0]);
    c.step({SummonEntity{"minecraft:egg", {6.5, 70, 6.5}, {}}});
    const auto egg = c.strict->dump().overworld().entities.front();
    require(c.write({BoundActor{egg.id, egg.uuid.high, egg.uuid.low, level}, Key::scale, Write::base_set, 1}) == attribute_entity, "not alive");
}
} // namespace
