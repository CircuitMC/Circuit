// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "../support/scenario.hpp"
#include <circuit/server/anvil.hpp>
#include <circuit/storage/checkpoint.hpp>

namespace {
using namespace circuit::test;
namespace anvil = circuit::server::anvil;
namespace storage = circuit::storage;
namespace fixture = circuit::test::column_fixture;
namespace fs = std::filesystem;
using fixture::Tag;
using fixture::TagType;
constexpr circuit::entity::Uuid realm{192, 311};
const anvil::ExportOptions output{.expected_entity_namespace = realm};

WorldDump farm(EntityKind species) {
    WorldDump state;
    state.entity_namespace = realm;
    state.next_entity_id = 1;
    state.time = 711;
    auto& level = state.level(DimensionId::overworld);
    level.chunks.push_back({.pos = {0, 0}});
    auto& e = level.entities.emplace_back(species);
    e.assign_spawn_id({state.next_entity_id++});
    e.uuid = {51, 67};
    e.last_tick = state.time;
    e.position = {4.5, 64, 3.5};
    auto& p = e.animal();
    p.no_gravity = p.timers.no_ai = true;
    if (species == EntityKind::chicken) p.timers.egg_lay_time = 1234;
    return state;
}

// Read and write the real entity slot with the independent column fixture.
Tag saved(const fs::path& source) {
    fixture::Directory scratch;
    fs::create_directory(scratch.root / "region");
    fs::copy_file(source / "entities/r.0.0.mca", scratch.root / "region/r.0.0.mca");
    return fixture::read(scratch.root);
}

void replace(const fs::path& source, Tag record, Tag actors) {
    fixture::Directory scratch;
    fs::create_directory(scratch.root / "region");
    record.set("Entities", std::move(actors));
    fixture::write(scratch.root, record);
    fs::copy_file(scratch.root / "region/r.0.0.mca", source / "entities/r.0.0.mca", fs::copy_options::overwrite_existing);
}

CIRCUIT_TEST("Anvil fixed animals retain exact species data, cause, fractional health and active fire") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        for (auto kind : {EntityKind::cow, EntityKind::chicken, EntityKind::sheep, EntityKind::pig}) {
            auto state = farm(kind);
            auto& body = state.level(DimensionId::overworld).entities.front();
            auto& p = body.animal();
            p.timers.arrow_fire = 421;
            if (kind == EntityKind::sheep) {
                p.sheared = true;
                p.wool_color = 12;
                p.love_cause = PlayerKey{0xfdd1259366df7484ULL, 0x8ac6a4de45f1908dULL};
                p.timers.in_love = 445;
            } else {
                p.timers.age = -1234;
                p.forced_age = 25;
                if (bundle.protocol == 772)
                    p.variant = kind == EntityKind::pig ? AnimalVariant::warm : AnimalVariant::cold;
            }
            body.velocity = {.1, .2, .3};
            require(body.set_animal_health(2.5f, static_cast<float>(AnimalInjury::maximum(kind)) - 2.5f),
                    "a past loss with no current cooldown");
            fixture::Directory dir;
            const auto path = dir.root / "world";
            const auto result = anvil::export_world(state, bundle, path, output);
            require(result && result->entities == 1, result ? "one fixed animal" : result.error());
            const auto root = saved(path);
            const auto& entry = root.find("Entities")->items().at(0);
            require(*entry.find("Fire") == Tag::short_(421) && *entry.find("Health") == Tag::float_(2.5f) &&
                    *entry.find("ForcedAge") == Tag::int_(p.forced_age) && *entry.find("NoAI") == Tag::byte(1) &&
                    *entry.find("NoGravity") == Tag::byte(1), "official numeric field types");
            if (bundle.protocol == 769)
                require(!entry.find("variant") && entry.find("HandItems")->items().size() == 2 &&
                        entry.find("ArmorDropChances")->items().size() == 4 && entry.find("FallDistance"),
                        "legacy empty equipment lists");
            else require(!entry.find("HandItems") && !entry.find("equipment") && entry.find("fall_distance") &&
                         ((entry.find("variant") != nullptr) == (kind != EntityKind::sheep)), "modern species variants");
            const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
            require(read && read->report.unsupported.empty() && read->state.overworld().entities.size() == 1,
                    read ? "no unsupported entries" : read.error());
            require(read->state.overworld().entities.at(0) == body, "the destination recovered the complete supported actor");
            const storage::Checkpoint checkpoint{version, std::string(portal_rules), 0, read->state, {}};
            require(storage::decode_checkpoint(storage::encode_checkpoint(checkpoint)) == checkpoint,
                    "the imported actor also survives a native save");
        }
    }
}

CIRCUIT_TEST("Anvil fixed animals reject unsupported fields as a whole before assigning a local identity") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        auto state = farm(EntityKind::pig);
        fixture::Directory dir;
        const auto world = dir.root / "source";
        require(anvil::export_world(state, bundle, world, output).has_value(), "create the subject");
        const auto root = saved(world);
        const auto& good = root.find("Entities")->items().front();
        require(!anvil::import_world(world, bundle), "imports require the world identity namespace");
        const auto& previous = **BundleRegistry::select_for_replay(version, player_rules);
        require(!anvil::import_world(world, previous, {.entity_namespace = realm}), "the old rules still reject livestock");
        const auto reject = [&](std::string key, Tag value) {
            auto bad = good;
            bad.set("UUID", Tag::int_array({0, 0, 0, 82}));
            bad.set(std::move(key), std::move(value));
            auto entries = Tag::list(TagType::compound);
            entries.push(std::move(bad));
            entries.push(good);
            replace(world, root, std::move(entries));
            const auto strict = anvil::import_world(world, bundle, {.entity_namespace = realm});
            require(!strict && strict.error().contains("entity minecraft:pig (1)"), "no partial input");
            const auto loose = anvil::import_world(world, bundle, {.unsupported = anvil::Unsupported::substitute,
                                                   .entity_namespace = realm});
            require(loose && loose->report.unsupported.at("entity minecraft:pig") == 1 &&
                    loose->state.next_entity_id == 2 && loose->state.overworld().entities == state.overworld().entities,
                    "only the complete animal survived and claimed the first logical id");
        };
        reject("NoAI", Tag::byte(0));
        reject("NoGravity", Tag::byte(2));
        reject("PersistenceRequired", Tag::byte(0));
        reject("Age", Tag::short_(0));
        reject("LoveCause", Tag::int_array({0, 0, 0}));
        reject("Health", Tag::double_(10.));
        reject("Fire", Tag::int_(200));
        reject("Fire", Tag::short_(-2));
        reject("Passengers", Tag::list(TagType::compound));
        reject("variant", Tag::string("minecraft:missing"));
        if (bundle.protocol == 769) reject("Saddle", Tag::boolean(true));
        else reject("equipment", Tag::compound());
    }
}

CIRCUIT_TEST("Anvil fixed animals cannot discard unsupported behavior or replace an existing world on rejection") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        fixture::Directory dir;
        auto state = farm(EntityKind::cow);
        const auto target = dir.root / "original";
        require(anvil::export_world(state, bundle, target, output).has_value(), "initial export");
        const auto before = saved(target);
        state.level(DimensionId::overworld).entities.front().animal().player_credit = 100;
        const auto rejected = dir.root / "rejected";
        require(!anvil::export_world(state, bundle, rejected, output) && !fs::exists(rejected) &&
                !fs::exists(rejected.string() + ".partial"), "a missing player source prevents export");
        require(!anvil::export_world(state, bundle, target, output) && saved(target) == before,
                "existing entity region remains intact");
    }
}
CIRCUIT_TEST("restored animal hurt imports the shown clock without a second native wound") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        fixture::Directory dir;
        const auto input = dir.root / "source";
        require(anvil::export_world(farm(EntityKind::cow), bundle, input, output).has_value(), "write a fixed cow");
        const auto root = saved(input);
        auto actor = root.find("Entities")->items().at(0);
        actor.set("Health", Tag::float_(3.f));
        for (int clock : {0, 1, 8, 10, -1, 11, 266}) {
            actor.set("HurtTime", Tag::short_(static_cast<std::int16_t>(clock)));
            auto entries = Tag::list(TagType::compound);
            entries.push(actor);
            replace(input, root, std::move(entries));
            const auto world = anvil::import_world(input, bundle, {.entity_namespace = realm});
            if (clock < 0 || clock > 10) {
                require(!world, "a malformed signed counter cannot truncate to a valid byte");
                continue;
            }
            require(world && world->state.overworld().entities.size() == 1, "one admitted wound");
            const auto& e = world->state.overworld().entities.front();
            require(e.animal_health() == 3 && !e.animal().injury.hurt_time &&
                    e.animal().restored_hurt == clock, "the display and damage windows differ");
            const auto target = dir.root / std::to_string(clock);
            require(anvil::export_world(world->state, bundle, target, output).has_value(), "return to an official save");
            const auto again = saved(target);
            require(*again.find("Entities")->items().at(0).find("HurtTime") == *actor.find("HurtTime"),
                    "no elapsed turns during conversion");
        }
    }
}

CIRCUIT_TEST("Anvil fixed animals initialize the first and all subsequent random streams in accepted order") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        auto state = farm(EntityKind::chicken);
        auto& actors = state.level(DimensionId::overworld).entities;
        for (const auto kind : {EntityKind::cow, EntityKind::pig, EntityKind::sheep}) {
            auto& e = actors.emplace_back(kind);
            e.assign_spawn_id({state.next_entity_id++});
            e.uuid = {51, 66 + e.id.value};
            e.last_tick = state.time;
            e.position = {4.5, 64, 3.5 + 2. * static_cast<double>(e.id.value)};
            e.animal().no_gravity = e.animal().timers.no_ai = true;
        }
        fixture::Directory dir;
        const auto target = dir.root / "source";
        require(anvil::export_world(state, bundle, target, output).has_value(), "export four fixed actors");
        const auto result = anvil::import_world(target, bundle, {.entity_namespace = realm});
        require(result && result->state.next_entity_id == 5 && result->state.overworld().entities == actors,
                result ? "each actor has the stream for its own accepted id" : result.error());
    }
}

Tag reordered(const Tag& value) {
    if (value.type() == TagType::list) {
        auto list = Tag::list(value.element());
        for (auto i = value.items().size(); i > 0; --i) list.push(reordered(value.items()[i - 1]));
        return list;
    }
    if (value.type() != TagType::compound) return value;
    auto result = Tag::compound();
    for (auto i = value.keys().size(); i > 0; --i)
        result.set(value.keys()[i - 1], reordered(value.items()[i - 1]));
    return result;
}

Tag changed(const Tag& list, std::size_t index, std::string key, Tag value) {
    auto result = Tag::list(TagType::compound);
    for (std::size_t i = 0; i < list.items().size(); ++i) {
        auto& item = result.push(list.items()[i]);
        if (i == index) item.set(std::move(key), std::move(value));
    }
    return result;
}

CIRCUIT_TEST("Anvil animal effects survive reordered lists with one copy of each modifier") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        for (auto species : {EntityKind::cow, EntityKind::sheep, EntityKind::chicken, EntityKind::pig}) {
            auto state = farm(species);
            auto& e = state.level(DimensionId::overworld).entities.front();
            require(e.set_splash_effects({{0, {{1, 2400, false, false, false}}}, {1, {{0, 1800}}},
                                          {7, {{2, 1200}}}, {9, {{0, 573, true, false, true}}},
                                          {11, {{0, -1}}}, {18, {{2, 33}, {1, 0}, {0, 55}}}}),
                    "visible, hidden, expired and infinite timers");
            fixture::Directory dir;
            const auto path = dir.root / "subject";
            const auto written = anvil::export_world(state, bundle, path, output);
            require(written.has_value(), written ? "" : written.error());
            const auto root = saved(path);
            auto actor = root.find("Entities")->items().front();
            const auto levels = *actor.find("active_effects");
            const auto attributes = *actor.find("attributes");
            const auto& speed = attributes.items().at(0);
            const auto& jump = attributes.items().at(1);
            const auto base = species == EntityKind::cow ? .2f : species == EntityKind::sheep ? .23f : .25f;
            require(*speed.find("base") == Tag::double_(base) && *jump.find("base") == Tag::double_(3.) &&
                    *speed.find("id") == Tag::string("minecraft:movement_speed") &&
                    *jump.find("id") == Tag::string("minecraft:safe_fall_distance"), "base attributes widen once");
            const auto& movement = speed.find("modifiers")->items();
            const auto& boost = jump.find("modifiers")->items().front();
            require(movement.size() == 2 && *movement[0].find("amount") == Tag::double_(2. * .2f) &&
                    *movement[1].find("amount") == Tag::double_(-.15f) &&
                    *movement[0].find("operation") == Tag::string("add_multiplied_total") &&
                    *boost.find("operation") == Tag::string("add_value") && *boost.find("amount") == Tag::double_(3.),
                    "one attribute modifier per active motion effect");
            const auto& poison = levels.items().back();
            const auto& hidden = *poison.find("hidden_effect");
            require(!hidden.find("id") && !hidden.find("duration") &&
                    *hidden.find("hidden_effect")->find("duration") == Tag::int_(55) &&
                    *levels.items().at(3).find("ambient") == Tag::byte(1) &&
                    *levels.items().at(3).find("show_icon") == Tag::byte(1) &&
                    *levels.items().at(3).find("show_particles") == Tag::byte(0), "sparse nested levels and independent flags");
            actor.set("active_effects", reordered(levels));
            actor.set("attributes", reordered(attributes));
            auto entries = Tag::list(TagType::compound);
            entries.push(std::move(actor));
            replace(path, root, std::move(entries));
            const auto loaded = anvil::import_world(path, bundle, {.entity_namespace = realm});
            require(loaded && loaded->state.overworld().entities == state.overworld().entities,
                    loaded ? "canonical levels restored" : loaded.error());
            const storage::Checkpoint cp{version, std::string(portal_rules), 0, loaded->state, {}};
            require(storage::decode_checkpoint(storage::encode_checkpoint(cp)) == cp, "native timers remain exact");
        }
    }
}

CIRCUIT_TEST("Anvil animal effects reject partial, duplicated, unrelated and inconsistent attribute state") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        auto state = farm(EntityKind::cow);
        auto& e = state.level(DimensionId::overworld).entities.front();
        require(e.set_splash_effects({{0, {{1, 900}, {0, 1200}}}, {1, {{0, 50}}}}), "paired movement effects");
        fixture::Directory dir;
        const auto path = dir.root / "before";
        require(anvil::export_world(state, bundle, path, output).has_value(), "save a known subject");
        const auto root = saved(path);
        const auto& actor = root.find("Entities")->items().front();
        const auto& attrs = *actor.find("attributes");
        const auto& modifiers = *attrs.items().at(0).find("modifiers");
        const auto& effects = *actor.find("active_effects");
        const auto reject = [&](std::string name, Tag field) {
            auto entry = actor;
            entry.set(std::move(name), std::move(field));
            auto records = Tag::list(TagType::compound);
            records.push(std::move(entry));
            replace(path, root, std::move(records));
            const auto strict = anvil::import_world(path, bundle, {.entity_namespace = realm});
            require(!strict && strict.error().contains("entity minecraft:cow (1)"), "malformed actor fails as a unit");
        };
        // An empty NBT list is always written with element type end.
        // Keep a value so this wrong element type survives the round trip.
        auto wrong_type = Tag::list(TagType::int_);
        wrong_type.push(Tag::int_(0));
        reject("attributes", std::move(wrong_type));
        reject("attributes", changed(attrs, 0, "base", Tag::double_(.2)));
        reject("attributes", changed(attrs, 0, "modifiers", changed(modifiers, 1, "amount", Tag::double_(0.))));
        reject("attributes", changed(attrs, 0, "modifiers", changed(modifiers, 1, "id", *modifiers.items()[0].find("id"))));
        reject("active_effects", changed(effects, 1, "id", Tag::string("minecraft:speed")));
        reject("active_effects", changed(effects, 1, "id", Tag::string("minecraft:unknown")));
        reject("active_effects", changed(effects, 1, "duration", Tag::short_(50)));
        reject("active_effects", changed(effects, 1, "show_icon", Tag::byte(2)));
        reject("active_effects", changed(effects, 0, "amplifier", Tag::byte(2)));
        auto hidden = *effects.items().front().find("hidden_effect");
        hidden.set("id", Tag::string("minecraft:speed"));
        reject("active_effects", changed(effects, 0, "hidden_effect", std::move(hidden)));
        require(e.set_splash_effects({{20, {{1, 20}}}}), "unrepresented health boost");
        const auto outside = dir.root / "rejected";
        require(!anvil::export_world(state, bundle, outside, output) && !fs::exists(outside),
                "unsupported effects do not create a world");
    }
}

CIRCUIT_TEST("Anvil animal effects preserve high amplifiers and accept only an unchanged materialized base") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        auto state = farm(EntityKind::sheep);
        auto& e = state.level(DimensionId::overworld).entities.front();
        fixture::Directory dir;
        for (int amp : {127, 128, 254, 255}) {
            require(e.set_splash_effects({{0, {{amp, 600}}}, {7, {{amp, 600}}}}), "signed boundary");
            const auto path = dir.root / std::to_string(amp);
            require(anvil::export_world(state, bundle, path, output).has_value(), "save the full amplifier");
            const auto root = saved(path);
            const auto& entry = root.find("Entities")->items().at(0);
            const auto& fields = entry.find("active_effects")->items();
            const auto& attrs = entry.find("attributes")->items();
            require(*fields.at(0).find("amplifier") == Tag::byte(static_cast<std::int8_t>(amp)) &&
                    *attrs.at(0).find("modifiers")->items().at(0).find("amount") == Tag::double_((amp + 1.) * .2f) &&
                    *attrs.at(1).find("modifiers")->items().at(0).find("amount") == Tag::double_(amp + 1.),
                    "a negative byte still represents a high unsigned amplifier");
            const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
            require(read && read->state.overworld().entities == state.overworld().entities,
                    read ? "no sign extension" : read.error());
        }
        require(e.set_splash_effects({}), "clear the visible levels");
        const auto path = dir.root / "base";
        require(anvil::export_world(state, bundle, path, output).has_value(), "save without active effects");
        const auto root = saved(path);
        for (const auto base : {static_cast<double>(.23f), .23}) {
            auto movement = Tag::compound();
            movement.set("id", Tag::string("minecraft:movement_speed"));
            movement.set("base", Tag::double_(base));
            auto attrs = Tag::list(TagType::compound);
            attrs.push(std::move(movement));
            replace(path, root, changed(*root.find("Entities"), 0, "attributes", std::move(attrs)));
            const auto result = anvil::import_world(path, bundle, {.entity_namespace = realm});
            if (base == .23f) require(result && result->state.overworld().entities == state.overworld().entities,
                                     "the exact widened default is inert");
            else require(!result, "a nearby custom base is significant");
        }
    }
}

CIRCUIT_TEST("animal attacker records recover both references independently across an untouched conversion") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        fixture::Directory dir;
        const auto input = dir.root / "source";
        require(anvil::export_world(farm(EntityKind::cow), bundle, input, output).has_value(), "initial subject");
        const auto root = saved(input);
        const auto& start = root.find("Entities")->items().at(0);
        const auto uuid = Tag::int_array({-1, -2, 3, 4});
        int test = 0;
        for (const auto& [age, time] : {std::pair{-100, -1}, {-9, 93}, {0, 100}, {1, 99},
                                        {9, 91}, {98, 2}, {99, 1}, {100, 0}}) {
            auto body = start;
            body.set("Health", Tag::float_(8.f));
            body.set("HurtByTimestamp", Tag::int_(age == 1 ? 0 : 17));
            body.set("last_hurt_by_mob", uuid);
            body.set("ticks_since_last_hurt_by_mob", Tag::int_(age));
            if (time >= 0) {
                body.set("last_hurt_by_player", uuid);
                body.set("last_hurt_by_player_memory_time", Tag::int_(time));
            }
            auto list = Tag::list(TagType::compound);
            list.push(body);
            replace(input, root, std::move(list));
            const auto result = anvil::import_world(input, bundle, {.entity_namespace = realm});
            if (bundle.protocol == 769) {
                require(!result, "legacy saves carry no such references");
                continue;
            }
            require(result && result->state.overworld().entities.size() == 1,
                    result ? "supported source" : result.error());
            const auto& e = result->state.overworld().entities.front();
            const auto cause = e.animal_attacker();
            require(cause.owner == PlayerKey{0xfffffffffffffffeULL, 0x300000004ULL} && cause.mob &&
                    cause.player == (time >= 0) && cause.elapsed(0) == -age && cause.loading &&
                    e.animal().player_credit == std::max(time, 0), "offline source and independent clocks");
            const auto saved_world = dir.root / std::to_string(++test);
            require(anvil::export_world(result->state, bundle, saved_world, output).has_value(),
                    "the imported cause remains representable");
            const auto fresh = saved(saved_world);
            require(circuit::protocol::nbt::canonical(fresh.find("Entities")->items().front()) ==
                    circuit::protocol::nbt::canonical(body), "untouched original clocks survive exactly");
            const storage::Checkpoint cp{version, std::string(portal_rules), 0, result->state, {}};
            require(storage::decode_checkpoint(storage::encode_checkpoint(cp)) == cp,
                    "pending timer conversion survives a native restart");
        }
        auto aged = start;
        aged.set("HurtByTimestamp", Tag::int_(101));
        auto actors = Tag::list(TagType::compound);
        actors.push(aged);
        replace(input, root, std::move(actors));
        const auto result = anvil::import_world(input, bundle, {.entity_namespace = realm});
        require(result && !result->state.overworld().entities.front().animal().player_credit,
                "an expired timestamp alone grants no credit");
        const auto destination = dir.root / "expired";
        require(anvil::export_world(result->state, bundle, destination, output).has_value() &&
                *saved(destination).find("Entities")->items().front().find("HurtByTimestamp") == Tag::int_(101),
                "expired source timestamp remains intact");
    }
}

CIRCUIT_TEST("animal attacker records never join unrelated UUIDs or infer missing timers") {
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.8", portal_rules);
    fixture::Directory dir;
    const auto input = dir.root / "subject";
    require(anvil::export_world(farm(EntityKind::cow), bundle, input, output).has_value(), "initial subject");
    const auto root = saved(input);
    auto target = root.find("Entities")->items().at(0);
    const auto uuid = Tag::int_array({1, 2, 3, 4});
    target.set("Health", Tag::float_(8.f));
    const auto refused = [&](const Tag& actor) {
        auto actors = Tag::list(TagType::compound);
        actors.push(actor);
        replace(input, root, std::move(actors));
        require(!anvil::import_world(input, bundle, {.entity_namespace = realm}), "reject the entire actor");
    };
    target.set("last_hurt_by_player_memory_time", Tag::int_(100));
    refused(target);
    target.set("last_hurt_by_player", uuid);
    target.set("last_hurt_by_mob", uuid);
    refused(target);
    target.set("ticks_since_last_hurt_by_mob", Tag::int_(0));
    const auto reject = [&](std::string key, Tag value) {
        auto copy = target;
        copy.set(std::move(key), std::move(value));
        refused(copy);
    };
    reject("last_hurt_by_player", Tag::int_array({1, 2, 3, 5}));
    reject("last_hurt_by_mob", Tag::int_array({0, 0, 0, 0}));
    reject("last_hurt_by_player", Tag::int_array({1, 2, 3}));
    reject("last_hurt_by_player_memory_time", Tag::int_(101));
    reject("last_hurt_by_player_memory_time", Tag::int_(-1));
    reject("last_hurt_by_player_memory_time", Tag::short_(100));
    reject("ticks_since_last_hurt_by_mob", Tag::int_(-101));
    reject("ticks_since_last_hurt_by_mob", Tag::int_(101));
    reject("ticks_since_last_hurt_by_mob", Tag::short_(0));
    reject("HurtByTimestamp", Tag::short_(0));
}

CIRCUIT_TEST("animal effect profile preserves unbound summon levels and a pending poison expiry in Anvil") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        const bool modern = bundle.protocol == 772;
        auto state = farm(EntityKind::cow);
        auto& body = state.level(DimensionId::overworld).entities.front();
        require(body.set_splash_effects({{0, {{1, 1200}}}, {1, {{1, 1200}}}, {7, {{1, 1200}}},
                                         {10, {{1, 200}}}, {13, {{1, 1200}}}, {17, {{1, 200}}}}),
                "an observed combination of visible levels");
        AnimalEffectProfile profile;
        profile.detached = modern ? 15 : 7;
        profile.expired_poison = effects::Level{255, 0, true, false, false};
        require(body.set_animal_effect_profile(profile), "a frozen actor can retain a pending expiry");
        fixture::Directory dir;
        for (int mode : {0, 1, 2}) {
            if (mode == 1) profile.speed_base = true;
            if (mode == 2) profile = {};
            require(body.set_animal_effect_profile(profile), "select the observed binding state");
            const auto path = dir.root / std::to_string(mode);
            const auto saved_actor = anvil::export_world(state, bundle, path, output);
            require(saved_actor.has_value(), saved_actor ? "export" : saved_actor.error());
            const auto root = saved(path);
            const auto& actor = root.find("Entities")->items().front();
            const auto& attributes = actor.find("attributes")->items();
            const auto& active = actor.find("active_effects")->items();
            if (mode < 2) {
                require(attributes.size() == static_cast<std::size_t>(mode) &&
                        (!mode || !attributes.front().find("modifiers")), "no implied movement changes");
                const auto& poison = active.back();
                require(active.size() == 7 && poison.find("id")->text() == "minecraft:poison" &&
                        !poison.find("duration") && *poison.find("amplifier") == Tag::byte(-1),
                        "zero duration is represented by the absence of the key");
            } else {
                require(active.size() == 6 && attributes.size() == (modern ? 3u : 2u),
                        "waypoint range exists only on the later release");
                if (modern) {
                    const auto& field = attributes.back();
                    const auto& change = field.find("modifiers")->items().front();
                    require(field.find("id")->text() == "minecraft:waypoint_transmit_range" &&
                            *field.find("base") == Tag::double_(0.) &&
                            change.find("id")->text() == "minecraft:effect.waypoint_transmit_range_hide" &&
                            *change.find("amount") == Tag::double_(-2.) &&
                            change.find("operation")->text() == "add_multiplied_total", "second level invisibility");
                }
            }
            const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
            require(read && read->state.overworld().entities == state.overworld().entities,
                    read ? "no implicit increase in speed or effect duration" : read.error());
        }
    }
}

} // namespace
