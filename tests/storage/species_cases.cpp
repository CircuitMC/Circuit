// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../../src/storage/species_markers.hpp"
#include "../support/check.hpp"
#include "format_records.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/creature_attributes.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/nbt.hpp>
#include <circuit/storage/world_directory.hpp>
#include <format>
#include <functional>
#include <utility>

namespace {
using namespace circuit::contracts;
using namespace circuit::gameplay;
using namespace circuit::storage::detail;
using circuit::test::require;
namespace storage = circuit::storage;
namespace wire = circuit::protocol;

constexpr circuit::entity::Uuid world{61, 7};
constexpr ChunkKey home{DimensionId::overworld, {-1, 0}};

storage::Checkpoint alone(const VersionBundle& bundle, EntityKind kind) {
    storage::Checkpoint c{std::string(bundle.id), std::string(portal_rules), 41, {}, {}};
    c.state.entity_namespace = world;
    c.state.time = 39;
    c.state.next_entity_id = 2;
    auto& level = c.state.level(home.dimension);
    level.chunks.push_back({home.pos, 1, ChunkLevel::unloaded, 34, 34});
    auto& e = level.entities.emplace_back(kind);
    e.assign_spawn_id({1});
    e.uuid = {8, 1};
    e.position = {-.25, 64, .5};
    e.last_tick = 34;
    e.seeded = true;
    if (e.has_ground_body()) (void)e.hostile_mob();
    // Farm animals live in the world as free walkers.
    if (animal_species(kind)) {
        e.animal().activity.origin = kind == EntityKind::cow ? animal::BreedOrigin::mobile : animal::BreedOrigin::walking_flock;
        if (kind == EntityKind::chicken) e.animal().timers.egg_lay_time = 6000;
    }
    return c;
}

ComponentPatch name(int protocol) {
    const auto& codec = *wire::ComponentCodec::for_protocol(protocol);
    auto text = wire::nbt::Tag::compound();
    text.set("text", wire::nbt::Tag::string("Echo"));
    text.set("italic", wire::nbt::Tag::boolean(false));
    wire::Writer w;
    wire::nbt::write_network(w, text);
    auto bytes = codec.canonical_value(AnimalName::custom_name, w.take(), {}).value();
    return ComponentPatch::make(protocol, {{AnimalName::custom_name, std::move(bytes)}}, {}, {});
}

// The attacker's memory at the end of its window, so that no payload needs
// a matching live credit. 769 keeps a different form from 772.
AnimalAttacker attacker(int protocol) {
    AnimalAttacker a;
    a.owner = {31, 5};
    a.player = true;
    a.player_stamp = -100;
    if (protocol == 769) {
        a.mob = a.live_769 = true;
        a.mob_stamp = a.player_stamp;
    }
    return a;
}

bool living(const Entity& e) {
    return animal_species(e.kind) || e.kind == EntityKind::endermite || e.undead_family() || e.fish_family() || e.has_ground_body();
}

struct Record {
    std::string_view name;
    // Applies the record. False when this species cannot have it.
    std::function<bool(Entity&, int protocol)> put;
    std::optional<SharedRecord> shared{};
};

std::vector<Record> records() {
    std::vector<Record> out;
    const auto shared = [&](SharedRecord which, std::string_view label, auto put) { out.push_back({label, put, which}); };
    const auto named = [](Entity& e, int protocol) { return e.set_animal_name(name(protocol), true); };
    const auto affected = [](Entity& e, int) {
        return e.set_splash_effects({{1, {{2, 340, false, true, true}}}});
    };
    for (std::size_t i = 0; i < shared_records; ++i) {
        // No default: a new shared record must state here how a creature gets it.
        switch (static_cast<SharedRecord>(i)) {
        case SharedRecord::attacker:
            shared(SharedRecord::attacker, "attacker",
                   [](Entity& e, int protocol) { return e.set_animal_attacker(attacker(protocol)); });
            break;
        case SharedRecord::name: shared(SharedRecord::name, "name", named); break;
        case SharedRecord::effects: shared(SharedRecord::effects, "effects", affected); break;
        case SharedRecord::undead_effects: shared(SharedRecord::undead_effects, "undead effects", affected); break;
        case SharedRecord::undead_traits:
            shared(SharedRecord::undead_traits, "undead traits", [](Entity& e, int) {
                if (!e.undead_family()) return false;
                e.undead().silent = e.undead().glowing = true;
                return true;
            });
            break;
        case SharedRecord::ground_roam:
            shared(SharedRecord::ground_roam, "ground roam", [](Entity& e, int) {
                return e.set_ground_roam(GroundRoam{{-3, 64, 2}, 0, 4});
            });
            break;
        }
    }
    out.push_back({"section rank", [](Entity& e, int) {
        if (!e.undead_family()) return false;
        e.undead().can_pick_up_loot = true;
        e.undead().set_arrival(3);
        return true;
    }});
    out.push_back({"leash", [](Entity& e, int) { return e.set_leash(Leash{.holder = {31, 5}}); }});
    // Health far above the limit of the kind, a modifier of its own and one
    // that the payload holds, and an attribute that is only listed.
    out.push_back({"attributes", [](Entity& e, int protocol) {
        using enum AttributeKey;
        using enum AttributeOperation;
        const double own = e.own_health();
        const float high = e.own_health() + 25.f;
        std::vector<SavedAttribute> list{
            {max_health, own + 20.25, {{"ev:m", 4.75, add_value}, {"ev:nothing", 0., add_multiplied_total}}},
            {follow_range, 40., {{"minecraft:random_spawn_bonus", -.0125, add_multiplied_base}}},
            {armor, {}, {}}, {scale, 1. / 3, {}}};
        if (!import_attributes(e, std::move(list), protocol)) return false;
        if (animal_species(e.kind)) return e.set_animal_health(high, 0);
        (e.undead_family() ? e.undead().health : e.fish_family() ? e.fish().health :
         e.kind == EntityKind::endermite ? e.endermite().health : e.hostile_mob().health) = high;
        return true;
    }});
    out.push_back({"tags", [](Entity& e, int) {
        auto tags = EntityTags::make({"kept"}).value();
        if (e.fish_family()) e.fish().tags = tags;
        else if (e.has_ground_body()) e.hostile_mob().tags = tags;
        else return e.set_projectile_tags(tags);
        return true;
    }});
    out.push_back({"contact", [](Entity& e, int) {
        e.frozen_ticks = 9;
        e.contact = {CreatureDrag::cobweb, true};
        e.air = 120;
        return true;
    }});
    out.push_back({"footsteps", [](Entity& e, int) {
        // Only a creature that can wear boots has them.
        if (!e.undead_family() && !equipped_kind(e.kind)) return false;
        e.footsteps = {{-1, 63, 0}, 1};
        return true;
    }});
    using Stage = EggVisit::Stage;
    for (const auto& [label, visit] : std::initializer_list<std::pair<std::string_view, EggVisit>>{
             {"wait for turtle eggs", {{}, 399, 0, Stage::waiting}},
             {"way to turtle eggs", {{-20, 61, 7}, 39, 2, Stage::going}},
             {"turtle eggs underfoot", {{-1, 64, 0}, 0, 61, Stage::trampling}}})
        out.push_back({label, [visit](Entity& e, int) {
            if (!e.zombie_family()) return false;
            e.egg_visit = visit;
            return true;
        }});
    out.push_back({"gateway", [](Entity& e, int) {
        e.gateway_wait = 40;
        return true;
    }});
    out.push_back({"locator", [](Entity& e, int protocol) {
        if (protocol != 772 || !e.waypoint_source()) return false;
        e.locator.edit().transmit = 32.;
        return true;
    }});
    return out;
}

CIRCUIT_TEST("every living species saves every retained record while it is alone in its column") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        std::vector<std::string> failures;
        std::size_t saved{};
        for (unsigned raw = 1; raw < entity_kind_count; ++raw) {
            const auto kind = static_cast<EntityKind>(raw);
            if (!living(Entity(kind))) {
                require(!species_marker(kind), "only a living creature has a species marker");
                continue;
            }
            require(static_cast<bool>(species_marker(kind)), std::format("{} has a marker", entity_kind_name(kind)));
            if (kind == EntityKind::happy_ghast && bundle.protocol == 769) continue; // added in 1.21.6
            const auto check = [&](std::string_view label, const storage::Checkpoint& c) {
                const auto& level = c.state.level(home.dimension);
                try {
                    const auto bytes = storage::encode_checkpoint(c);
                    const auto whole = storage::decode_checkpoint(bytes);
                    const auto column = decode_column(encode_column(level, 55), home, 55);
                    if (!whole) failures.push_back(std::format("{} {}: {}", entity_kind_name(kind), label, whole.error()));
                    else if (*whole != c) failures.push_back(std::format("{} {}: {}", entity_kind_name(kind), label,
                                                                         first_difference(whole->state, c.state)));
                    else if (!column) failures.push_back(std::format("{} {} column: {}", entity_kind_name(kind), label, column.error()));
                    else if (*column != level) failures.push_back(std::format("{} {}: column differs", entity_kind_name(kind), label));
                    else {
                        // The server writes creatures into column files and
                        // leaves only their markers in the header.
                        circuit::test::MemoryFilesystem disk;
                        storage::WorldDirectory(disk, "/world", c.bundle_id, c.rules_id, world).checkpoint_columns(c).value();
                        storage::WorldDirectory reader(disk, "/world", c.bundle_id, c.rules_id, world);
                        const auto split = reader.recover();
                        if (!split) failures.push_back(std::format("{} {} split: {}", entity_kind_name(kind), label, split.error()));
                        else if (!*split || (**split).checkpoint != c)
                            failures.push_back(std::format("{} {}: split save differs", entity_kind_name(kind), label));
                        else ++saved;
                    }
                } catch (const std::exception& e) {
                    failures.push_back(std::format("{} {}: {}", entity_kind_name(kind), label, e.what()));
                }
            };
            const auto plain = alone(bundle, kind);
            check("plain", plain);
            auto full = plain;
            for (const auto& record : records()) {
                auto c = plain;
                auto& e = c.state.level(home.dimension).entities.front();
                const bool can = record.put(e, bundle.protocol);
                // The setters define what a creature can have; the storage
                // table must agree in both directions. Undead share one
                // setter for effects but keep them behind their own marker.
                if (record.shared == SharedRecord::effects || record.shared == SharedRecord::undead_effects)
                    require(can == (carries(e, SharedRecord::effects) || carries(e, SharedRecord::undead_effects)),
                            std::format("{} effects", entity_kind_name(kind)));
                else if (record.shared == SharedRecord::name)
                    require(!can || carries(e, SharedRecord::name) || carries(e, SharedRecord::undead_traits),
                            std::format("{} name", entity_kind_name(kind)));
                else if (record.shared)
                    require(can == carries(e, *record.shared), std::format("{} {}", entity_kind_name(kind), record.name));
                if (!can) continue;
                require(c != plain, std::format("{} {} changes the entity", entity_kind_name(kind), record.name));
                check(record.name, c);
                (void)record.put(full.state.level(home.dimension).entities.front(), bundle.protocol);
            }
            check("all records", full);
        }
        std::string text;
        for (const auto& line : failures) text += "\n  " + line;
        require(failures.empty(), std::format("{}: {} saved, {} failed{}", game, saved, failures.size(), text));
    }
}

CIRCUIT_TEST("every spawner target saves in a cage and in a cart while it is alone in its column") {
    constexpr BlockPos cell{-1, -59, 6};
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        std::string failures;
        for (auto raw = std::to_underlying(SpawnerMob::endermite); raw <= std::to_underlying(SpawnerMob::creaking); ++raw) {
            const PassiveSpawner cage(static_cast<SpawnerMob>(raw));
            if (cage.mob == SpawnerMob::happy_ghast && bundle.protocol == 769) continue; // added in 1.21.6
            for (const bool cart : {false, true}) {
                auto c = alone(bundle, EntityKind::minecart);
                auto& level = c.state.level(home.dimension);
                if (cart) {
                    CartData data;
                    data.type = CartType::spawner;
                    data.cage = cage;
                    level.entities.front().minecart().load = CartRecord(data);
                } else {
                    level.entities.clear();
                    level.next_block_entity_order = 1;
                    const auto block = registry::find_block(bundle.schema.content_release, "spawner").value();
                    level.blocks.emplace_back(cell, BlockState::registered(registry::block(block).default_state).raw());
                    auto& entry = level.block_entities.emplace_back(cell, BlockEntity{}).second;
                    entry.kind = BlockType::other;
                    entry.spawner = cage;
                }
                try {
                    const auto whole = storage::decode_checkpoint(storage::encode_checkpoint(c));
                    const auto column = decode_column(encode_column(level, 55), home, 55);
                    if (!whole || !column) failures += std::format("\n  {} {}: {}", raw, cart, !whole ? whole.error() : column.error());
                    else if (*whole != c || *column != circuit::test::column_payload(level))
                        failures += std::format("\n  {} {}: differs", raw, cart);
                } catch (const std::exception& e) {
                    failures += std::format("\n  {} {}: {}", raw, cart, e.what());
                }
            }
        }
        require(failures.empty(), std::format("{}:{}", game, failures));
    }
}

CIRCUIT_TEST("a visit to turtle eggs is refused out of its bounds and on other creatures") {
    using Stage = EggVisit::Stage;
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.8", portal_rules);
    const auto refused = [&](EntityKind kind, EggVisit visit) {
        auto c = alone(bundle, kind);
        c.state.level(home.dimension).entities.front().egg_visit = visit;
        try {
            return !storage::decode_checkpoint(storage::encode_checkpoint(c));
        } catch (const std::exception&) { return true; }
    };
    constexpr BlockPos nest{3, 64, 3};
    require(!refused(EntityKind::husk, {nest, 0, 0, Stage::going}), "a husk on its way");
    for (const EggVisit wrong : {EggVisit{{}, 401, 0, Stage::waiting}, {nest, 5, 0, Stage::waiting}, {nest, 40, 0, Stage::going}, {nest, 0, 3, Stage::going},
                                 {nest, 0, 62, Stage::trampling}, {nest, 1, 0, Stage::trampling}, {{40'000'000, 64, 0}, 0, 0, Stage::going},
                                 {{0, 5000, 0}, 0, 0, Stage::going}, {nest, 0, 0, static_cast<Stage>(4)}})
        require(refused(EntityKind::husk, wrong), std::format("stage {} with {} turns and {} steps", std::to_underlying(wrong.stage), wrong.turns, wrong.steps));
    require(refused(EntityKind::skeleton, {nest, 0, 0, Stage::going}), "a skeleton");

    // A world without a visit keeps its bytes, and a cut or changed record is refused.
    const auto plain = storage::encode_checkpoint(alone(bundle, EntityKind::husk));
    auto c = alone(bundle, EntityKind::husk);
    c.state.level(home.dimension).entities.front().egg_visit = {nest, 7, 1, Stage::going};
    const auto bytes = storage::encode_checkpoint(c);
    require(bytes.size() > plain.size() && digest(c.state) != digest(alone(bundle, EntityKind::husk).state), "the visit is stored and counts");
}

CIRCUIT_TEST("a shared record marker needs a species that can carry it") {
    for (std::size_t i = 0; i < shared_records; ++i) {
        const auto record = static_cast<SharedRecord>(i);
        CheckpointFormat format{player_format};
        bool CheckpointFormat::*flag = record == SharedRecord::attacker ? &CheckpointFormat::animal_attacker :
            record == SharedRecord::name ? &CheckpointFormat::animal_names :
            record == SharedRecord::effects ? &CheckpointFormat::splash_effects :
            record == SharedRecord::undead_effects ? &CheckpointFormat::undead_effects :
            record == SharedRecord::undead_traits ? &CheckpointFormat::undead_traits : &CheckpointFormat::ground_roams;
        format.*flag = true;
        require(!format.hosts(record) && !format.valid(), "no creature");
        for (unsigned raw = 1; raw < entity_kind_count; ++raw) {
            const Entity body(static_cast<EntityKind>(raw));
            const auto marker = species_marker(body.kind);
            if (!marker) continue;
            auto marked = format;
            marker.set(marked);
            // Species of one marker share the answer of the ones that can.
            if (carries(body, record))
                require(marked.hosts(record) && marked.valid(), std::format("{} carries record {}", entity_kind_name(body.kind), i));
        }
    }
}
} // namespace
