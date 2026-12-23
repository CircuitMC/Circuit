// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include <circuit/runtime/strict.hpp>
#include "../support/scenario.hpp"
#include <circuit/protocol/nbt.hpp>

namespace {
using namespace circuit::test;
namespace wire = circuit::protocol;

ComponentPatch label(int protocol) {
    wire::Writer out;
    auto value = wire::nbt::Tag::compound();
    value.set("bold", wire::nbt::Tag::boolean(true));
    value.set("text", wire::nbt::Tag::string("Frost"));
    wire::nbt::write_network(out, value);
    return ComponentPatch::make(protocol, {{AnimalName::custom_name, out.take()}}, {}, {});
}

CIRCUIT_TEST("animal names preserve style, visibility and forced persistence across independent sparse updates") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto text = label(bundle.protocol);
        const auto& other = **BundleRegistry::select_for_replay(bundle.protocol == 769 ? "java-1.21.8" : "java-1.21.4",
                                                                portal_rules);
        for (auto kind : {EntityKind::cow, EntityKind::sheep, EntityKind::pig, EntityKind::chicken, EntityKind::endermite}) {
            WorldDump world;
            auto& e = world.level(DimensionId::overworld).entities.emplace_back(kind);
            e.seeded = true;
            if (kind == EntityKind::endermite) e.endermite().lifetime = 51;
            else {
                e.animal().no_gravity = e.animal().timers.no_ai = true;
                if (kind == EntityKind::chicken) e.animal().timers.egg_lay_time = 0;
            }
            const auto plain = e;
            const auto original = digest(world);
            require(e.set_animal_name({}, true) && e.animal_name_visible() && e.animal_name().empty() && e != plain &&
                    digest(world) != original, "visibility can be set on an unnamed animal");
            require(e.set_animal_name(text, true) && e.supports_animal_name(bundle) && !e.supports_animal_name(other) &&
                    !e.has_active_kind(player_rules) && !entity_payload_fault(e), "a name belongs to its release");
            const auto named = e;
            const auto previous = digest(world);
            require(e.set_animal_name(text, true, true) && e != named && digest(world) != previous &&
                    e.animal_display().persistent && !named.animal_display().persistent, "persistence affects identity");
            if (kind != EntityKind::endermite) {
                AnimalTraits traits;
                traits.left_handed = true;
                require(e.set_animal_traits(traits) && e.animal_name() == text, "traits retain a name");
                traits.persistent = false;
                require(!e.set_animal_traits(traits), "forced persistence cannot conflict with saved traits");
                require(e.set_animal_traits({}), "clear the separate traits");
            }
            auto restored = plain;
            require(restored.restore_fields(kind, e.fields()) && restored == e && restored.animal_name() == text &&
                    restored.animal_name_visible(), "flat projection survives a restore");
            auto invalid = e.fields();
            invalid.animal_name.text = {};
            require(!restored.restore_fields(kind, invalid) && restored == e, "reject persistence without a name");
            require(e.set_animal_name({}, false) && e == plain && digest(world) == original, "exact legacy projection");
        }
    }
}

CIRCUIT_TEST("animal names reject malformed text and unrelated item fields without replacing a valid display") {
    Entity body{EntityKind::cow};
    const auto good = label(769);
    require(body.set_animal_name(good, false), "initial name");
    const auto before = body;
    auto bytes = good.added().front().value;
    for (auto bad : {label(770), ComponentPatch::make(769, {{6, bytes}}, {}, {}),
                     ComponentPatch::make(769, {{5, bytes}}, {7}, {}),
                     ComponentPatch::make(769, {{5, {std::byte{8}}}}, {}, {}),
                     ComponentPatch::make(769, {{5, {std::byte{1}, std::byte{0}}}}, {}, {})}) {
        require(!body.set_animal_name(bad, true) && body == before, "unsupported release, field or tag");
    }
    bytes.push_back(std::byte{0});
    require(!body.set_animal_name(ComponentPatch::make(769, {{5, bytes}}, {}, {}), false) && body == before,
            "a name is exactly one text value");
    Entity item{EntityKind::item};
    require(!item.set_animal_name(good, true) && !item.animal_display().present(), "other payloads stay unchanged");
}

namespace rt = circuit::runtime;
constexpr auto home = DimensionId::overworld;
constexpr PlayerPresence visitor{{1, 777}, {.5, -63, .5}};

WorldDump turn(const VersionBundle& bundle, const rt::EngineOptions& options, const WorldDump& state,
               const std::vector<Command>& commands = {}) {
    auto strict = rt::strict_engine_factory()(bundle, 41, options, &state);
    auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, options, &state);
    strict->advance(commands);
    oracle->advance(commands);
    const auto result = strict->dump();
    require(result == oracle->dump() && strict->events() == oracle->events() && strict->trace() == oracle->trace() &&
            strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(),
            "the name and persistence decisions agree on both engines");
    return result;
}

CIRCUIT_TEST("animal names forced by tags remove livestock from the passive cap without freeing their occupied space") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        rt::EngineOptions native;
        native.native_plains_habitat = true;
        native.flat_layers = {{"minecraft:grass_block", 1}};
        native.overworld_spawn = {0, -64, 0};
        WorldDump seed;
        seed.entity_namespace = circuit::entity::Uuid{91, 86};
        seed.next_entity_id = 1;
        seed.time = 398;
        Admissions admit;
        auto before = turn(bundle, native, seed, admit({ticket(2, {2, 0}, 2), SetGameRule{"randomTickSpeed", 0}, visitor}));
        auto& herd = before.level(home).entities;
        const auto name = label(bundle.protocol);
        for (unsigned i = 0; i < 10; ++i) {
            auto& cow = herd.emplace_back(EntityKind::cow);
            const auto id = before.next_entity_id++;
            cow.assign_spawn_id({id});
            cow.uuid = {18, id};
            cow.position = {2.5 + i, -63, 1.5};
            cow.seeded = cow.on_ground = true;
            cow.last_tick = before.time;
            cow.animal().activity.origin = animal::BreedOrigin::wild_cow;
            require(cow.set_animal_name(name, false), "a display by itself does not change persistence");
        }
        require(turn(bundle, native, before).next_entity_id == 11, "all ten still count");
        require(herd.back().set_animal_name(name, false, true), "one tag forces persistence");
        const auto after = turn(bundle, native, before);
        require(after.next_entity_id > 11 && after.level(home).entities.at(9).animal_display().persistent,
                "a new group fits without removing the tagged animal");
    }
}

CIRCUIT_TEST("animal names from tags freeze endermite age and distance removal but still obey peaceful difficulty") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        WorldDump seed;
        seed.entity_namespace = circuit::entity::Uuid{91, 86};
        seed.next_entity_id = 1;
        seed.difficulty = 2;
        Admissions admit;
        auto world = turn(bundle, {}, seed, admit({ticket(7, {}, 0), visitor}));
        auto& mite = world.level(home).entities.emplace_back(EntityKind::endermite);
        mite.assign_spawn_id({world.next_entity_id++});
        mite.uuid = {18, 1};
        mite.position = {1.5, -60, 1.5};
        mite.seeded = true;
        mite.last_tick = world.time;
        const auto name = label(bundle.protocol);
        const auto far = admit({PlayerPresence{visitor.player, {215.5, -63, .5}}});
        mite.endermite().lifetime = 2399;
        require(mite.set_animal_name(name, false) && turn(bundle, {}, world).level(home).entities.empty(),
                "a name on a spawn egg does not stop aging");
        mite.endermite().lifetime = 126;
        require(turn(bundle, {}, world, far).level(home).entities.empty(), "ordinary distance removal");
        require(mite.set_animal_name(name, false, true), "tagged");
        const auto away = turn(bundle, {}, world, far);
        require(away.level(home).entities.at(0).endermite().lifetime == 126,
                "the tagged mite remains even when the only player leaves");
        mite.endermite().lifetime = 2399;
        auto almost = turn(bundle, {}, world);
        require(almost.level(home).entities.at(0).endermite().lifetime == 2399,
                "age remains fixed on the last permitted turn");
        almost.difficulty = 0;
        require(turn(bundle, {}, almost).level(home).entities.empty(), "peaceful removes a tagged mite on the next turn");
    }
}
} // namespace
