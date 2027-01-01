// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
// One player on a stone floor in both engines. Every step is also saved and read.
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/operation_fault.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test::court {
namespace rt = circuit::runtime;
namespace disk = circuit::storage;
using circuit::gameplay::OperationFault;
using Write = SetAttribute::Write;
using Key = AttributeKey;
inline constexpr PlayerKey subject{17, 20};
inline constexpr Vec3 feet{8.5, 64., 8.5};
inline constexpr auto level = DimensionId::overworld;
inline constexpr std::array games{"java-1.21.4", "java-1.21.8"};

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
        step({ticket(11, {0, 0}, 2)});
        std::vector<CommandBody> floor{SetGameRule{"randomTickSpeed", 0},
                                       SetGameRule{"naturalRegeneration", 0}, SetDifficulty{2}, SetGameRule{"doMobSpawning", 0}};
        for (int x = 4; x < 12; ++x) for (int z = 4; z < 12; ++z) floor.push_back(place({x, 63, z}, blocks::stone()));
        floor.push_back(PlayerPresence{subject, feet});
        floor.push_back(PlayerMode{subject, 0});
        step(std::move(floor));
        require(strict->block(level, {4, 63, 4}) == blocks::stone(), "the floor");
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
    static std::string_view name_of(EntityKind kind) {
        const auto name = entity_type_name(kind, 0);
        return name.starts_with("minecraft:") ? name.substr(10) : name;
    }
    // A creature with the given type name, as a command or an opened save makes it.
    Entity birth(std::string_view kind, Vec3 at) {
        if (kind == "cow") step({SpawnAnimal{.species = AnimalSpecies::cow, .position = at, .mobile_cow = true}});
        else if (kind == "chicken") step({SpawnAnimal{.species = AnimalSpecies::chicken, .position = at, .egg_lay_time = 6000, .mobile_livestock = true}});
        else if (kind == "zombie") step({SpawnZombie{.position = at, .persistent = true}});
        else {
            auto state = step();
            std::uint8_t id = 0;
            while (!entity_descriptor(static_cast<EntityKind>(id)) || name_of(static_cast<EntityKind>(id)) != kind)
                require(++id != 0, "no creature " + std::string(kind));
            auto& e = state.level(level).entities.emplace_back(static_cast<EntityKind>(id));
            e.id = {state.next_entity_id++};
            e.uuid = {e.id.value, 7};
            e.position = at;
            e.seeded = true;
            e.last_tick = state.time;
            const auto fault = entity_payload_fault(e);
            require(!fault, std::string(kind) + ": " + std::string(fault.value_or("")));
            open(state);
        }
        const auto state = strict->dump();
        require(!state.overworld().entities.empty(), std::string(kind) + " is there");
        return state.overworld().entities.back();
    }
    static BoundActor person() { return {{}, subject.hi, subject.lo, level}; }

    PlayerInventory inventory() const { return *strict->player(subject); }
    const LivingState living() const { return inventory().avatar->living; }
    double value(attributes::Attribute a) const {
        return attributes::value(player::attributes(inventory(), nullptr)[static_cast<std::size_t>(a)]);
    }
};

} // namespace circuit::test::court
