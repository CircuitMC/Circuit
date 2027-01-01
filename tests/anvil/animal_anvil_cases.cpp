// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "../support/scenario.hpp"
#include <circuit/server/anvil.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <circuit/gameplay/items.hpp>
#include <fstream>
#include <iterator>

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
    if (species == EntityKind::endermite) {
        e.seeded = true;
        e.own_random = circuit::gameplay::animal::birth_random(e.id);
        return state;
    }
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

CIRCUIT_TEST("primed TNT keeps its owner in Anvil") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (const circuit::entity::Uuid by : {circuit::entity::Uuid{41, 58}, {}}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        auto state = farm(EntityKind::endermite);
        auto& bomb = state.level(DimensionId::overworld).entities.front();
        bomb.set_kind(EntityKind::primed_tnt);
        bomb.tnt() = {37, by};
        fixture::Directory dir;
        const auto path = dir.root / "world";
        const auto result = anvil::export_world(state, bundle, path, output);
        require(result && result->entities == 1, result ? "one entity" : result.error());
        const auto root = saved(path);
        require((root.find("Entities")->items().at(0).find("owner") != nullptr) == (by != circuit::entity::Uuid{}), "an owner only if known");
        const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
        require(read && read->report.unsupported.empty() && read->state.overworld().entities.size() == 1,
                read ? "imported" : read.error());
        require(read->state.overworld().entities[0].tnt() == TntPayload{37, by}, "fuse and owner");
    }
}

CIRCUIT_TEST("a nested skeleton rider keeps its own identity, gear, seat, tags and damage history") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        auto state = farm(EntityKind::endermite);
        auto& list = state.level(DimensionId::overworld).entities;
        list.reserve(2);
        auto& horse = list.front();
        horse.set_kind(EntityKind::skeleton_horse);
        auto& a = horse.mob().edit_equipped();
        std::get<MountData>(a.profile.data).tame = true;
        auto& rider = list.emplace_back(EntityKind::skeleton);
        rider.assign_spawn_id({state.next_entity_id++});
        a.jockey = rider.id;
        rider.uuid = {41, 996};
        rider.last_tick = horse.last_tick;
        rider.position = horse.position;
        rider.position.y += .6187500357627869;
        rider.velocity.y = -.08 * .98f;
        rider.gateway_wait = 17;
        auto& s = rider.skeleton();
        s.health = 17.5f;
        s.restored_hurt = 3;
        s.persistent = true;
        s.cooled = bundle.protocol == 769;
        s.attributes = {7, 2, 6, 1};
        UndeadProfile gear;
        gear.follow_bonus = -.017;
        gear.equipment[0] = {items::bow, 1};
        gear.equipment[5] = {items::iron_helmet, 1};
        if (bundle.protocol == 769) gear.drop_chances.fill(.085f);
        else gear.drop_chances[0] = gear.drop_chances[5] = .085f;
        require(s.loadout.set(gear) && rider.set_projectile_tags(*EntityTags::make({"rider"})), "equipped rider");
        fixture::Directory dir;
        const auto path = dir.root / "world";
        const auto result = anvil::export_world(state, bundle, path, output);
        require(result && result->entities == 2, result ? "count each actor once" : result.error());
        const auto root = saved(path);
        auto actors = root.find("Entities")->items();
        require(actors.size() == 1 && actors[0].find("Passengers"), "only the horse is at the top level");
        const auto& riders = actors[0].find("Passengers")->items();
        require(riders.size() == 1 && *riders.front().find("id") == Tag::string("minecraft:skeleton") &&
                riders.front().find(bundle.protocol == 769 ? "ArmorItems" : "equipment"), "nested rider with armor");
        const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
        require(read && read->report.unsupported.empty() && read->state.overworld().entities.size() == 2,
                read ? "complete pair imported" : read.error());
        const auto& restored = read->state.overworld().entities;
        const auto& carrier = restored[restored[0].uuid == horse.uuid ? 0 : 1];
        const auto& passenger = restored[restored[0].uuid == rider.uuid ? 0 : 1];
        require(carrier.uuid == horse.uuid && passenger.uuid == rider.uuid && carrier.jockey() == passenger.id &&
                passenger.position == rider.position && passenger.velocity == rider.velocity &&
                passenger.gateway_wait == 17 && passenger.skeleton() == s, "resolve the new logical id via UUID");
        for (bool duplicate : {false, true}) {
            auto bad = riders.front();
            if (duplicate) bad.set("UUID", *actors[0].find("UUID"));
            else bad.set("Passengers", Tag::list(TagType::compound));
            auto entry = actors[0];
            entry.set("Passengers", Tag::list(TagType::compound)).push(std::move(bad));
            auto broken = Tag::list(TagType::compound);
            broken.push(std::move(entry));
            replace(path, root, std::move(broken));
            require(!anvil::import_world(path, bundle, {.entity_namespace = realm}), "reject cycles and duplicate UUIDs");
        }
    }
}

CIRCUIT_TEST("Anvil preserves both leash shapes without saving a transient knot") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        for (bool tied : {true, false}) {
            auto state = farm(EntityKind::cow);
            auto& body = state.level(DimensionId::overworld).entities.front();
            Leash link;
            if (tied) link.fence = BlockPos{5, 63, 2};
            else link.holder = {0xff311782acf5a494ULL, 0x441130789fcabb7eULL};
            if (bundle.protocol == 772) link.home = BlockPos{5, 63, 2};
            require(body.set_leash(link), "canonical attachment");
            fixture::Directory dir;
            const auto path = dir.root / "world";
            const auto written = anvil::export_world(state, bundle, path, output);
            require(written && written->entities == 1, written ? "one living record" : written.error());
            const auto root = saved(path);
            const auto& data = root.find("Entities")->items().at(0);
            const auto* tag = data.find("leash");
            require(tag && (tied ? *tag == Tag::int_array({5, 63, 2}) :
                                    tag->type() == TagType::compound && tag->find("UUID") &&
                                    tag->find("UUID")->array().size() == 4), "anchor by cell or UUID");
            const auto restored = anvil::import_world(path, bundle, {.entity_namespace = realm});
            require(restored && restored->state.overworld().entities == state.overworld().entities,
                    restored ? "actor with unmaterialized holder" : restored.error());
        }
    }
}

CIRCUIT_TEST("a living transmitter keeps its icon and base range across an entity region round trip") {
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.8", portal_rules);
    auto state = farm(EntityKind::cow);
    auto& body = state.level(DimensionId::overworld).entities.front();
    auto& locator = body.locator.edit();
    locator.transmit = 32.;
    locator.icon.color = 5592575;
    fixture::Directory temp;
    const auto path = temp.root / "world";
    const auto result = anvil::export_world(state, bundle, path, output);
    require(result && result->entities == 1, result ? "one animal" : result.error());
    const auto root = saved(path);
    const auto& entry = root.find("Entities")->items().at(0);
    const auto* icon = entry.find("locator_bar_icon");
    require(icon && icon->find("style") && icon->find("style")->text() == "minecraft:default" &&
            icon->find("color") && icon->find("color")->integer() == 5592575, "explicit default style");
    const auto restored = anvil::import_world(path, bundle, {.entity_namespace = realm});
    require(restored && restored->report.unsupported.empty() &&
            restored->state.overworld().entities.size() == 1 &&
            restored->state.overworld().entities.front() == body, "full actor settings");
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
            require(loose && fixture::names_only(*loose, "minecraft:pig", state.overworld().entities),
                    "only the complete animal survived and claimed the first logical id");
        };
        reject("NoAI", Tag::byte(0));
        reject("NoGravity", Tag::byte(2));
        reject("PersistenceRequired", Tag::byte(2));
        reject("LeftHanded", Tag::byte(-1));
        reject("Age", Tag::short_(0));
        reject("LoveCause", Tag::int_array({0, 0, 0}));
        reject("Health", Tag::double_(10.));
        reject("Fire", Tag::int_(200));
        reject("Fire", Tag::short_(-2));
        const auto rotation = [&](float yaw, float pitch) {
            auto angles = Tag::list(TagType::float_);
            angles.push(Tag::float_(yaw));
            angles.push(Tag::float_(pitch));
            reject("Rotation", std::move(angles));
        };
        rotation(-360.f, 0.f);
        rotation(0.f, 90.125f);
        reject("Rotation", Tag::list(TagType::float_));
        reject("Rotation", Tag::list(TagType::double_));
        if (bundle.protocol == 769) reject("FallDistance", Tag::float_(-1.f));
        else reject("fall_distance", Tag::double_(-1.));
        reject("Passengers", Tag::list(TagType::compound));
        reject("variant", Tag::string("minecraft:missing"));
        if (bundle.protocol == 769) reject("Saddle", Tag::byte(2));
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

// A changed attribute of the first creature comes back from an export as it was read.
void keep(const fs::path& world, const Tag& root, const circuit::contracts::VersionBundle& bundle, const fs::path& copy, const Tag& attributes) {
    replace(world, root, changed(*root.find("Entities"), 0, "attributes", attributes));
    const auto read = anvil::import_world(world, bundle, {.entity_namespace = realm});
    require(read.has_value(), read ? "" : read.error());
    require(anvil::export_world(read->state, bundle, copy, output).has_value(), "write the changed attribute");
    const auto again = saved(copy);
    // A compound has no order of its keys.
    using circuit::protocol::nbt::canonical;
    require(canonical(*again.find("Entities")->items().at(0).find("attributes")) == canonical(attributes), "the changed attribute is unchanged");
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
        reject("attributes", changed(attrs, 0, "modifiers", changed(modifiers, 1, "amount", Tag::double_(0.))));
        reject("attributes", changed(attrs, 0, "modifiers", changed(modifiers, 1, "id", *modifiers.items()[0].find("id"))));
        // A changed base does not hide a modifier that an active effect lacks or has otherwise.
        const auto slow = changed(attrs, 0, "base", Tag::double_(.2));
        auto first = Tag::list(TagType::compound);
        first.push(modifiers.items().at(0));
        reject("attributes", changed(slow, 0, "modifiers", std::move(first)));
        reject("attributes", changed(slow, 0, "modifiers", changed(modifiers, 1, "amount", Tag::double_(0.))));
        reject("active_effects", changed(effects, 1, "id", Tag::string("minecraft:speed")));
        reject("active_effects", changed(effects, 1, "id", Tag::string("minecraft:unknown")));
        reject("active_effects", changed(effects, 1, "duration", Tag::short_(50)));
        reject("active_effects", changed(effects, 1, "show_icon", Tag::byte(2)));
        reject("active_effects", changed(effects, 0, "amplifier", Tag::byte(2)));
        auto hidden = *effects.items().front().find("hidden_effect");
        hidden.set("id", Tag::string("minecraft:speed"));
        reject("active_effects", changed(effects, 0, "hidden_effect", std::move(hidden)));
        keep(path, root, bundle, dir.root / "kept", changed(attrs, 0, "base", Tag::double_(.2)));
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
            replace(path, root, changed(*root.find("Entities"), 0, "attributes", attrs));
            const auto result = anvil::import_world(path, bundle, {.entity_namespace = realm});
            require(result && (result->state.overworld().entities == state.overworld().entities) == (base == .23f),
                    "the exact widened default is inert and a nearby custom base is significant");
            if (base != .23f) keep(path, root, bundle, dir.root / "near", attrs);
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

CIRCUIT_TEST("Anvil preserves a spectral hit with no duration key only for the visible impact frame") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        auto state = farm(EntityKind::cow);
        auto& body = state.level(DimensionId::overworld).entities.front();
        const auto glow = effects::id("glowing").value();
        fixture::Directory dir;
        for (auto ticks : {-1, 1, 173, 2147483647, 0}) {
            require(body.set_splash_effects({{glow, {{0, ticks}}}}), "glowing level from a spectral hit");
            const auto path = dir.root / std::to_string(ticks);
            const auto write = anvil::export_world(state, bundle, path, output);
            require(write.has_value(), write ? "one cow" : write.error());
            const auto root = saved(path);
            const auto& actor = root.find("Entities")->items().front();
            const auto& visible = actor.find("active_effects")->items().front();
            auto expected = Tag::compound();
            expected.set("id", Tag::string("minecraft:glowing"));
            if (ticks) expected.set("duration", Tag::int_(ticks));
            expected.set("show_icon", Tag::boolean(true));
            require(visible == expected, "duration is absent only for a zero-duration spectral hit");
            const auto loaded = anvil::import_world(path, bundle, {.entity_namespace = realm});
            require(loaded && loaded->state.overworld().entities.front().animal_effects() == body.animal_effects(),
                    loaded ? "retain exact glowing ticks and visibility" : loaded.error());
            const storage::Checkpoint cp{game, std::string(portal_rules), 0, loaded->state, {}};
            require(storage::decode_checkpoint(storage::encode_checkpoint(cp)) == cp, "glowing survives a checkpoint");
            if (ticks) continue;
            for (int k = 0; k < 4; ++k) {
                auto bad = expected;
                if (k == 0) bad.set("duration", Tag::int_(0));
                if (k == 1) bad.set("id", Tag::string("minecraft:speed"));
                if (k == 2) bad.set("amplifier", Tag::byte(1));
                if (k == 3) bad.set("show_icon", Tag::boolean(false));
                auto list = Tag::list(TagType::compound);
                list.push(std::move(bad));
                auto cow = actor;
                cow.set("active_effects", std::move(list));
                auto all = Tag::list(TagType::compound);
                all.push(std::move(cow));
                replace(path, root, std::move(all));
                require(!anvil::import_world(path, bundle, {.entity_namespace = realm}),
                        "a different missing duration or noncanonical impact is unsupported");
            }
        }
    }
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

CIRCUIT_TEST("animal effect profile loads complete mobile records through Anvil and a native checkpoint") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        for (auto kind : {EntityKind::cow, EntityKind::pig, EntityKind::sheep, EntityKind::chicken}) {
            auto state = farm(kind);
            auto& e = state.level(DimensionId::overworld).entities.front();
            auto& p = e.animal();
            p.no_gravity = p.timers.no_ai = false;
            using enum animal::BreedOrigin;
            p.activity.origin = kind == EntityKind::cow ? mobile : walking_flock;
            if (kind == EntityKind::pig) {
                p.timers.age = -14000;
                p.forced_age = 25;
                p.activity.origin = born;
            }
            const double amount = kind == EntityKind::pig ? 0.043891678814848095 : -0.028910469358539175;
            require(e.set_animal_traits({true, false, true, amount}), "a distinct loaded walking origin");
            if (kind == EntityKind::cow) {
                e.velocity = {.125, -.25, .0625};
                e.fall_distance = bundle.protocol == 769 ? 1.4345574378967285 : 1.4345574080944061;
                p.restored_hurt = 8;
                require(e.set_animal_health(3.f, 7.f), "unprotected health loss before a save");
            }
            if (kind == EntityKind::chicken) {
                const auto strength = effects::id("strength").value();
                require(e.set_splash_effects({{strength, {{1, 600}}}}), "no attack modifier on a chicken");
            }
            fixture::Directory dir;
            const auto path = dir.root / "source";
            const auto result = anvil::export_world(state, bundle, path, output);
            require(result && result->entities == 1, result ? "one mobile body" : result.error());
            const auto root = saved(path);
            const auto& tag = root.find("Entities")->items().at(0);
            require(!tag.find("NoAI") && !tag.find("NoGravity") && *tag.find("LeftHanded") == Tag::byte(1) &&
                    *tag.find("PersistenceRequired") == Tag::byte(0), "absence and explicit false are field specific");
            const auto& follow = tag.find("attributes")->items().at(0);
            const auto& modifier = follow.find("modifiers")->items().at(0);
            require(*follow.find("id") == Tag::string("minecraft:follow_range") &&
                    *follow.find("base") == Tag::double_(16.) &&
                    *modifier.find("id") == Tag::string("minecraft:random_spawn_bonus") &&
                    *modifier.find("operation") == Tag::string("add_multiplied_base") &&
                    *modifier.find("amount") == Tag::double_(amount), "the complete signed double modifier");
            const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
            require(read && read->report.unsupported.empty() && read->state.overworld().entities.size() == 1 &&
                    read->state.overworld().entities.front() == e, read ? "the movement and wound survived" : read.error());
            const storage::Checkpoint c{version, std::string(portal_rules), 0, read->state, {}};
            const auto bytes = storage::encode_checkpoint(c);
            require(bytes.at(11) == std::byte{119} && storage::decode_checkpoint(bytes) == c,
                    "the imported entity is also a native checkpoint actor");
        }
    }
}

// Observed on both releases: 44 kinds of entity, creatures among them,
// come back from a save at y 330 and at y -70.
CIRCUIT_TEST("Anvil keeps creatures above the ceiling and below the floor of a world") {
    using enum EntityKind;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        for (auto kind : {cow, pig, sheep, chicken, endermite, horse, wolf, enderman, witch, breeze,
                          cod, salmon, zombie, husk, drowned, skeleton, stray, villager, zombie_villager}) {
            for (const double y : {64., 331.25, 4300., -90.5}) {
                const auto place = std::format("{} at {} on {}", static_cast<int>(kind), y, version);
                WorldDump state;
                state.entity_namespace = realm;
                state.next_entity_id = 1;
                state.time = 711;
                auto& level = state.level(DimensionId::overworld);
                level.chunks.push_back({.pos = {0, 0}});
                auto& e = level.entities.emplace_back(kind);
                e.assign_spawn_id({state.next_entity_id++});
                e.uuid = {51, 67};
                e.last_tick = state.time;
                e.position = {4.5, y, 3.5};
                e.velocity = {0, .25, 0};
                e.seeded = true;
                e.own_random = animal::birth_random(e.id);
                if (animal_species(kind)) {
                    auto& p = e.animal();
                    if (kind == chicken) p.timers.egg_lay_time = 1234;
                    p.timers.no_ai = p.no_gravity = false;
                    p.activity.origin = animal::BreedOrigin::born;
                    require(e.set_animal_traits({true}), "a walking animal");
                }
                const storage::Checkpoint c{version, std::string(portal_rules), 0, state, {}};
                require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, place + ": a state the server itself saves");
                fixture::Directory dir;
                const auto path = dir.root / "world";
                const auto written = anvil::export_world(state, bundle, path, output);
                require(written && written->entities == 1, place + ": " + (written ? "one record" : written.error()));
                const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
                require(read.has_value(), place + ": " + (read ? "" : read.error()));
                const auto& back = read->state.overworld().entities;
                require(read->report.unsupported.empty() && back.size() == 1 && back.front().kind == kind &&
                        back.front().uuid == e.uuid && back.front().position == e.position &&
                        back.front().velocity == e.velocity, place + ": the creature returns to its place");
                const storage::Checkpoint again{version, std::string(portal_rules), 0, read->state, {}};
                require(storage::decode_checkpoint(storage::encode_checkpoint(again)) == again, place + ": and can be saved");
            }
        }
    }
}

// The riders of a boat sit up to a block off its middle, here one of them in the
// next column. A region holds them with their boat.
CIRCUIT_TEST("Anvil keeps a boat whose riders sit in two columns") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (const double z : {16.2, 15.8}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        auto state = farm(EntityKind::cow);
        auto& level = state.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {0, 1}});
        state.next_entity_id = 4;
        const auto front = level.entities.front();
        level.entities[0].position = {4.5, 64.1875, z + .4f};
        auto& rear = level.entities.emplace_back(front);
        rear.assign_spawn_id({2});
        rear.uuid = {52, 67};
        rear.position = {4.5, 64.1875, z - .4f};
        auto& hull = level.entities.emplace_back(EntityKind::boat);
        hull.assign_spawn_id({3});
        hull.uuid = {53, 67};
        hull.last_tick = state.time;
        hull.position = {4.5, 64., z};
        hull.boat().ride.edit().seats[0].creature = {1};
        hull.boat().ride.edit().seats[1].creature = {2};
        const storage::Checkpoint c{version, std::string(portal_rules), 0, state, {}};
        require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "a state the server itself saves");
        fixture::Directory dir;
        const auto path = dir.root / "world";
        const auto written = anvil::export_world(state, bundle, path, output);
        require(written && written->entities == 3, written ? "three bodies" : written.error());
        const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
        require(read.has_value(), read ? "" : read.error());
        const auto& back = read->state.overworld().entities;
        const auto boat = std::ranges::find(back, EntityKind::boat, &Entity::kind);
        require(read->report.unsupported.empty() && back.size() == 3 && boat != back.end(), "all are back");
        for (std::size_t i = 0; i < 2; ++i) {
            const auto rider = std::ranges::find(back, boat->boat().ride.read().seats[i].creature, &Entity::id);
            require(rider != back.end() && rider->uuid == circuit::entity::Uuid{51 + i, 67}, "on the seat it had");
            require(rider->position.x == boat->position.x && rider->position.z == boat->position.z, "over the middle");
        }
    }
}

CIRCUIT_TEST("animal effect profile requires a complete follow range modifier before allocating an identity") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        auto state = farm(EntityKind::cow);
        auto& e = state.level(DimensionId::overworld).entities.front();
        require(e.set_animal_traits({false, false, true, -0.10018235823376372}), "signed follow modifier");
        fixture::Directory dir;
        const auto path = dir.root / "subject";
        require(anvil::export_world(state, bundle, path, output).has_value(), "fixed record with a modifier");
        const auto root = saved(path);
        const auto& good = root.find("Entities")->items().front();
        const auto& attrs = *good.find("attributes");
        const auto& modifiers = *attrs.items().at(0).find("modifiers");
        const auto reject = [&](Tag replacement) {
            auto bad = good;
            bad.set("UUID", Tag::int_array({0, 0, 0, 88}));
            bad.set("attributes", std::move(replacement));
            auto entries = Tag::list(TagType::compound);
            entries.push(std::move(bad));
            entries.push(good);
            replace(path, root, std::move(entries));
            require(!anvil::import_world(path, bundle, {.entity_namespace = realm}), "reject the complete bad record");
            const auto loose = anvil::import_world(path, bundle, {.unsupported = anvil::Unsupported::substitute,
                                                           .entity_namespace = realm});
            require(loose && fixture::names_only(*loose, "minecraft:cow", state.overworld().entities),
                    "substitution reports the whole rejected entity before accepting the good one");
        };
        reject(changed(attrs, 0, "modifiers", changed(modifiers, 0, "amount", Tag::float_(.25f))));
        auto duplicate = modifiers;
        duplicate.push(modifiers.items().at(0));
        reject(changed(attrs, 0, "modifiers", std::move(duplicate)));
        keep(path, root, bundle, dir.root / "base", changed(attrs, 0, "base", Tag::double_(17.)));
        keep(path, root, bundle, dir.root / "operation",
             changed(attrs, 0, "modifiers", changed(modifiers, 0, "operation", Tag::string("add_multiplied_total"))));
    }
}

CIRCUIT_TEST("animal effect profile preserves release specific names, independent visibility and persistence") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        const bool old = bundle.protocol == 769;
        auto june = Tag::compound();
        june.set("color", Tag::string("blue"));
        june.set("text", Tag::string("June"));
        june.set("bold", Tag::byte(1));
        if (old) june = Tag::string(R"({"text":"June","bold":true,"color":"blue"})");
        const auto aster = Tag::string(old ? R"("Aster")" : "Aster");
        fixture::Directory dir;
        const auto path = dir.root / "actors";
        require(anvil::export_world(farm(EntityKind::cow), bundle, path, output).has_value(), "initial cow");
        const auto root = saved(path);
        const auto canonical = old ? Tag::string(R"({"bold":true,"color":"blue","text":"June"})") :
            circuit::protocol::nbt::canonical(june);
        ComponentPatch styled;
        for (int i = 0; i != 5; ++i) {
            auto actor = root.find("Entities")->items().at(0);
            const bool visible = i == 0 || i == 2;
            const bool persistent = i == 3;
            actor.set("PersistenceRequired", Tag::boolean(persistent));
            if (i != 0) actor.set("CustomName", i == 1 ? aster : i == 4 ? canonical : june);
            if (visible) actor.set("CustomNameVisible", Tag::boolean(true));
            auto list = Tag::list(TagType::compound);
            list.push(actor);
            replace(path, root, std::move(list));
            const auto world = anvil::import_world(path, bundle, {.entity_namespace = realm});
            require(world && world->state.overworld().entities.size() == 1, world ? "one named animal" : world.error());
            const auto& e = world->state.overworld().entities.front();
            require(e.animal_traits().persistent == persistent && !e.animal_display().persistent &&
                    e.animal_name_visible() == visible && e.animal_name().empty() == (i == 0),
                    "naming at summon does not force the name tag's persistence");
            if (i == 2) styled = e.animal_name();
            if (i > 2) require(e.animal_name() == styled, "the same style in either object key order");
            const storage::Checkpoint c{game, std::string(portal_rules), 0, world->state, {}};
            const auto data = storage::encode_checkpoint(c);
            require(data.at(11) == std::byte{120} && storage::decode_checkpoint(data) == c,
                    "a display can survive alongside independent traits");
            const auto destination = dir.root / std::to_string(i);
            require(anvil::export_world(world->state, bundle, destination, output).has_value(), "export the display");
            const auto after = saved(destination);
            const auto& tag = after.find("Entities")->items().at(0);
            require(bool(tag.find("CustomNameVisible")) == visible && bool(tag.find("CustomName")) == (i != 0) &&
                    (!i || *tag.find("CustomName") == (i == 1 ? aster : canonical)) &&
                    *tag.find("PersistenceRequired") == Tag::boolean(persistent), "the native text and field types survived");
        }
    }
}

CIRCUIT_TEST("animal effect profile rejects malformed display data as an entire record") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        auto state = farm(EntityKind::sheep);
        fixture::Directory dir;
        const auto path = dir.root / "origin";
        require(anvil::export_world(state, bundle, path, output).has_value(), "initial sheep");
        const auto root = saved(path);
        const auto& good = root.find("Entities")->items().at(0);
        const auto reject = [&](std::string key, Tag value) {
            auto bad = good;
            bad.set("UUID", Tag::int_array({0, 0, 0, 87}));
            bad.set(std::move(key), std::move(value));
            auto list = Tag::list(TagType::compound);
            list.push(std::move(bad));
            list.push(good);
            replace(path, root, std::move(list));
            const auto failed = anvil::import_world(path, bundle, {.entity_namespace = realm});
            require(!failed && failed.error().contains("entity minecraft:sheep (1)"), "reject the named entity once");
            const auto loose = anvil::import_world(path, bundle, {.unsupported = anvil::Unsupported::substitute,
                                                     .entity_namespace = realm});
            require(loose && fixture::names_only(*loose, "minecraft:sheep", state.overworld().entities),
                    "the second actor still owns the first local identity");
        };
        reject("CustomName", Tag::int_(5));
        reject("CustomNameVisible", Tag::byte(-1));
        reject("CustomNameVisible", Tag::int_(1));
        if (bundle.protocol == 769) {
            reject("CustomName", Tag::string("missing JSON quoting"));
            reject("CustomName", Tag::string(R"({"text":"June","text":"Aster"})"));
            reject("CustomName", Tag::string(R"({"text":"June","bold":1})"));
            reject("CustomName", Tag::string(R"({"text":"June","unhandled":true})"));
        } else reject("CustomName", Tag::compound());
    }
}

CIRCUIT_TEST("animal effect profile imports independent NoAI and NoGravity with exact rotation and stored motion") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        for (auto kind : {EntityKind::cow, EntityKind::chicken, EntityKind::pig, EntityKind::sheep}) {
            auto state = farm(kind);
            auto& all = state.level(DimensionId::overworld).entities;
            const auto seed = all.front();
            all.clear();
            for (unsigned i = 0; i < 4; ++i) {
                auto& body = all.emplace_back(seed);
                body.seeded = false;
                body.assign_spawn_id({i + 1});
                body.uuid.low += i;
                body.position.x += i * 2;
                body.velocity = {.125, -.25, .0625};
                body.fall_distance = 2.25;
                auto& p = body.animal();
                p.timers.no_ai = i & 1;
                p.no_gravity = i & 2;
                if (!p.timers.no_ai) {
                    using enum animal::BreedOrigin;
                    p.activity.origin = kind == EntityKind::cow ? mobile : walking_flock;
                    if (kind == EntityKind::pig) {
                        p.timers.age = -14000;
                        p.activity.origin = born;
                    }
                    if (p.activity.walking()) p.activity.yaw = 267.75f;
                }
                const AnimalTraits traits{.mobile = !p.timers.no_ai, .persistent = false,
                    .held_motion = p.timers.no_ai, .floating = !p.timers.no_ai && p.no_gravity,
                    .yaw = p.timers.no_ai ? 91.5f : -92.25f, .pitch = p.timers.no_ai ? -12.25f : 24.5f};
                require(body.set_animal_traits(traits), "four gravity and AI combinations");
            }
            state.next_entity_id = 5;
            fixture::Directory dir;
            const auto path = dir.root / "subjects";
            const auto result = anvil::export_world(state, bundle, path, output);
            require(result && result->entities == 4, result ? "four written records" : result.error());
            const auto root = saved(path);
            const auto& records = root.find("Entities")->items();
            for (unsigned i = 0; i < 4; ++i) {
                const auto& record = records.at(i);
                const auto& rotation = *record.find("Rotation");
                require(bool(record.find("NoAI")) == bool(i & 1) && bool(record.find("NoGravity")) == bool(i & 2) &&
                        rotation.element() == TagType::float_ && rotation.items().size() == 2 &&
                        rotation.items()[0] == Tag::float_(i & 1 ? 91.5f : -92.25f) &&
                        rotation.items()[1] == Tag::float_(i & 1 ? -12.25f : 24.5f), "the source angles stay signed");
            }
            const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
            require(read && read->state.overworld().entities == all,
                    read ? "rotation, fall distance and unspent velocity survive" : read.error());
            const storage::Checkpoint c{game, std::string(portal_rules), 0, read->state, {}};
            require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,
                    "an imported body remains eligible for a native cold load");
        }
    }
}

CIRCUIT_TEST("animal effect profile rejects duplicate v15 entity keys before substitution can overwrite a name") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        fixture::Directory dir;
        const auto path = dir.root / "actors";
        require(anvil::export_world(farm(EntityKind::cow), bundle, path, output).has_value(), "initial animal");
        const auto root = saved(path);
        auto actor = root.find("Entities")->items().front();
        const bool nested = bundle.protocol == 772;
        if (nested) {
            auto name = Tag::compound();
            name.set("text", Tag::string("June"));
            name.set("Dupl", Tag::string("Aster"));
            actor.set("CustomName", std::move(name));
        } else actor.set("Dupl", Tag::short_(20));
        auto list = Tag::list(TagType::compound);
        list.push(std::move(actor));
        replace(path, root, std::move(list));
        // The ordinary NBT builder enforces unique keys. Overwrite a
        // four-byte placeholder in the uncompressed region fixture.
        const auto file = path / "entities/r.0.0.mca";
        std::fstream bytes(file, std::ios::binary | std::ios::in | std::ios::out);
        const std::string contents{std::istreambuf_iterator<char>(bytes), {}};
        const auto at = contents.find("Dupl");
        require(at != std::string::npos && contents.rfind("Dupl") == at, "one key to replace");
        bytes.seekp(static_cast<std::streamoff>(at));
        bytes.write(nested ? "text" : "Fire", 4);
        bytes.close();
        require(bytes.good(), "replace the duplicate key without changing any lengths");
        for (auto policy : {anvil::Unsupported::reject, anvil::Unsupported::substitute}) {
            const auto read = anvil::import_world(path, bundle, {.unsupported = policy, .entity_namespace = realm});
            if (policy == anvil::Unsupported::reject)
                require(!read && read.error().contains("malformed NBT"), "malformed input cannot allocate an identity");
            else require(read && read->state.next_entity_id == 1 && read->state.overworld().entities.empty() &&
                         fixture::names(read->report, "chunk", "malformed NBT"), "the chunk's entities are left out and named");
        }
        const auto& earlier = **BundleRegistry::select_for_replay(game, player_rules);
        const auto old = anvil::import_world(path, earlier, {.unsupported = anvil::Unsupported::substitute,
                                                            .entity_namespace = realm});
        require(old && old->report.unsupported.at("entity minecraft:cow") == 1 &&
                old->state.overworld().entities.empty(), "earlier rules still omit an unsupported animal");
    }
}


CIRCUIT_TEST("endermite traits retain signed ages, motion, attack modifiers and visibility across an Anvil save") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        for (unsigned shape = 0; shape < 4; ++shape) {
            auto state = farm(EntityKind::endermite);
            auto& e = state.level(DimensionId::overworld).entities.front();
            auto& m = e.endermite();
            e.velocity = {.125, -.25, .0625};
            e.fall_distance = 2.25;
            m.yaw = m.head_yaw = 91.5f;
            m.pitch = -12.25f;
            m.health = 3;
            m.activity.arrow_fire = 119;
            m.traits = {bool(shape & 1), bool(shape & 2), true, true, 8, {}, -.028910469358539175};
            constexpr int ages[]{-2, 0, 2399, 2400};
            m.set_lifetime(ages[shape]);
            const bool weak = shape & 1;
            const auto strike = effects::id(weak ? "weakness" : "strength").value();
            require(e.set_splash_effects({{0, {{1, 600}}}, {strike, {{1, 600}}}}) &&
                    e.set_animal_name({}, true), "speed and the corresponding attack modifier");
            fixture::Directory dir;
            const auto origin = dir.root / "subject";
            const auto result = anvil::export_world(state, bundle, origin, output);
            require(result && result->entities == 1, result ? "one mite" : result.error());
            const auto root = saved(origin);
            const auto& entry = root.find("Entities")->items().at(0);
            require(*entry.find("id") == Tag::string("minecraft:endermite") &&
                    *entry.find("Lifetime") == Tag::int_(ages[shape]) &&
                    *entry.find("PersistenceRequired") == Tag::byte(1) &&
                    *entry.find("CustomNameVisible") == Tag::byte(1) && !entry.find("CustomName") &&
                    *entry.find("HurtTime") == Tag::short_(8) && *entry.find("Fire") == Tag::short_(119) &&
                    (entry.find("NoAI") != nullptr) == m.traits.no_ai &&
                    (entry.find("NoGravity") != nullptr) == m.traits.no_gravity &&
                    !entry.find("Age") && !entry.find("InLove") && !entry.find("variant"),
                    "separate visibility and unambiguous species fields");
            const auto& attrs = entry.find("attributes")->items();
            const auto& attack = attrs.at(1);
            const auto& modifier = attack.find("modifiers")->items().at(0);
            require(attrs.size() == 3 && *attack.find("id") == Tag::string("minecraft:attack_damage") &&
                    *attack.find("base") == Tag::double_(2.) &&
                    *modifier.find("amount") == Tag::double_(weak ? -8. : 6.) &&
                    *modifier.find("id") == Tag::string(weak ? "minecraft:effect.weakness" : "minecraft:effect.strength") &&
                    *modifier.find("operation") == Tag::string("add_value"), "only the visible effect modifies attack");
            const auto read = anvil::import_world(origin, bundle, {.entity_namespace = realm});
            require(read && read->report.unsupported.empty() && read->state.overworld().entities == state.overworld().entities,
                    read ? "all fields restored" : read.error());
            const storage::Checkpoint cp{game, std::string(portal_rules), 0, read->state, {}};
            require(storage::decode_checkpoint(storage::encode_checkpoint(cp)) == cp, "native and Anvil agree");
        }
    }
}

CIRCUIT_TEST("endermite traits reject unrepresentable activity before Anvil export and malformed actor fields on import") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        auto state = farm(EntityKind::endermite);
        auto& body = state.level(DimensionId::overworld).entities.front();
        body.endermite().traits.no_ai = true;
        fixture::Directory dir;
        const auto origin = dir.root / "source";
        require(anvil::export_world(state, bundle, origin, output).has_value(), "baseline region");
        const auto root = saved(origin);
        const auto good = root.find("Entities")->items().at(0);
        const auto& old = **BundleRegistry::select_for_replay(game, player_rules);
        require(!anvil::import_world(origin, old, {.entity_namespace = realm}) && !anvil::import_world(origin, bundle),
                "v15 and destination identity are required");
        const auto reject_export = [&](auto change) {
            auto subject = state;
            change(subject.level(DimensionId::overworld).entities.front().endermite());
            const auto output_path = dir.root / "declined";
            require(!anvil::export_world(subject, bundle, output_path, output) && !fs::exists(output_path) &&
                    !fs::exists(output_path.string() + ".partial"), "no partial destination");
            require(!anvil::export_world(subject, bundle, origin, output) && saved(origin) == root,
                    "the existing region remains intact");
        };
        reject_export([](auto& m) { m.activity.target = {999, 1}; });
        reject_export([](auto& m) { m.activity.attack_delay = 20; });
        reject_export([](auto& m) { m.head_yaw = 5; });
        reject_export([](auto& m) { m.hurt_time = 10; });
        const auto reject = [&](std::string key, Tag value) {
            auto bad = good;
            bad.set("UUID", Tag::int_array({0, 0, 0, 82}));
            bad.set(std::move(key), std::move(value));
            auto actors = Tag::list(TagType::compound);
            actors.push(std::move(bad));
            actors.push(good);
            replace(origin, root, std::move(actors));
            const auto strict = anvil::import_world(origin, bundle, {.entity_namespace = realm});
            require(!strict && strict.error().contains("entity minecraft:endermite (1)"), "no partial actor");
            const auto loose = anvil::import_world(origin, bundle, {.unsupported = anvil::Unsupported::substitute,
                                                   .entity_namespace = realm});
            require(loose && fixture::names_only(*loose, "minecraft:endermite", state.overworld().entities),
                    "only the complete actor consumes a logical id");
        };
        reject("Lifetime", Tag::short_(0));
        reject("NoAI", Tag::byte(2));
        reject("NoGravity", Tag::byte(0));
        reject("Health", Tag::float_(8.5f));
        reject("HurtTime", Tag::short_(11));
        reject("Age", Tag::int_(0));
        reject("Passengers", Tag::list(TagType::compound));
        auto attributes = Tag::list(TagType::compound);
        auto attack = Tag::compound();
        attack.set("id", Tag::string("minecraft:attack_damage"));
        attack.set("base", Tag::double_(3.));
        attributes.push(std::move(attack));
        keep(origin, root, bundle, dir.root / "attack", attributes);
    }
}

CIRCUIT_TEST("creature air keeps each signed Anvil short and refuses a lossy region rewrite") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        auto state = farm(EntityKind::cow);
        auto& herd = state.level(DimensionId::overworld).entities;
        for (auto kind : {EntityKind::pig, EntityKind::sheep, EntityKind::chicken, EntityKind::endermite}) {
            auto member = farm(kind).overworld().entities.front();
            member.id = {state.next_entity_id++};
            member.own_random = circuit::gameplay::animal::birth_random(member.id);
            member.uuid = {51, 66 + member.id.value};
            herd.push_back(member);
        }
        constexpr int meters[]{INT16_MIN, -19, 0, 301, INT16_MAX};
        for (std::size_t i = 0; i < herd.size(); ++i) herd.at(i).air = meters[i];
        fixture::Directory dir;
        const auto path = dir.root / "subjects";
        const auto result = anvil::export_world(state, bundle, path, output);
        require(result && result->entities == herd.size(), result ? "five complete records" : result.error());
        const auto raw = saved(path);
        const auto& actors = raw.find("Entities")->items();
        for (std::size_t i = 0; i < actors.size(); ++i)
            require(*actors.at(i).find("Air") == Tag::short_(static_cast<std::int16_t>(meters[i])),
                    "release short even above the normal limit");
        const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
        require(read && read->state.overworld().entities == herd, read ? "all air clocks restored" : read.error());
        for (const auto invalid : {INT16_MIN - 1, INT16_MAX + 1}) {
            herd.back().air = invalid;
            const storage::Checkpoint cp{game, std::string(portal_rules), 0, state, {}};
            require(storage::decode_checkpoint(storage::encode_checkpoint(cp)) == cp, "native record stays lossless");
            const auto fresh = dir.root / "declined";
            require(!anvil::export_world(state, bundle, fresh, output) && !fs::exists(fresh) &&
                    !fs::exists(fresh.string() + ".partial") && !anvil::export_world(state, bundle, path, output) &&
                    saved(path) == raw, "a narrowed meter cannot replace a region");
        }
        auto malformed = actors.at(0);
        malformed.set("Air", Tag::int_(INT16_MIN));
        auto next = Tag::list(TagType::compound);
        next.push(std::move(malformed));
        replace(path, raw, std::move(next));
        require(!anvil::import_world(path, bundle, {.entity_namespace = realm}), "reject the wrong numeric type");
        const auto loose = anvil::import_world(path, bundle,
            {.unsupported = anvil::Unsupported::substitute, .entity_namespace = realm});
        require(loose && loose->report.losses.size() == 1 && fixture::names(loose->report, " at ", "minecraft:cow") &&
                loose->state.overworld().entities.size() < 2, "explicit substitution names the bad actor");
    }
}

CIRCUIT_TEST("creature air coexists with signed Anvil TicksFrozen including omitted zero and hidden negative counts") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        auto state = farm(EntityKind::cow);
        auto& herd = state.level(DimensionId::overworld).entities;
        for (auto kind : {EntityKind::pig, EntityKind::sheep, EntityKind::chicken, EntityKind::endermite}) {
            auto member = farm(kind).overworld().entities.front();
            member.id = {state.next_entity_id++};
            member.own_random = circuit::gameplay::animal::birth_random(member.id);
            member.uuid = {51, 66 + member.id.value};
            herd.push_back(member);
        }
        constexpr int counts[]{0, 140, -20, INT32_MAX, INT32_MIN};
        for (std::size_t i = 0; i < herd.size(); ++i) {
            herd.at(i).air = -19;
            herd.at(i).frozen_ticks = counts[i];
        }
        fixture::Directory dir;
        const auto path = dir.root / "frozen";
        const auto result = anvil::export_world(state, bundle, path, output);
        require(result && result->entities == herd.size(), result ? "complete frozen herd" : result.error());
        const auto raw = saved(path);
        const auto& group = *raw.find("Entities");
        for (std::size_t i = 0; i < group.items().size(); ++i) {
            const auto* field = group.items().at(i).find("TicksFrozen");
            require(counts[i] ? field && *field == Tag::int_(counts[i]) : !field, "optional signed int");
        }
        const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
        require(read && read->state.overworld().entities == herd, read ? "all frost counts restored" : read.error());
        replace(path, raw, changed(group, 0, "TicksFrozen", Tag::int_(0)));
        const auto plain = anvil::import_world(path, bundle, {.entity_namespace = realm});
        require(plain && plain->state.overworld().entities == herd, "explicit canonical zero");
        replace(path, raw, changed(group, 0, "TicksFrozen", Tag::short_(0)));
        require(!anvil::import_world(path, bundle, {.entity_namespace = realm}),
                "reject a wrong numeric type even at the default");
    }
}

CIRCUIT_TEST("creature air and contact use release region semantics across a real entity reload") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        for (auto kind : {EntityKind::cow, EntityKind::endermite}) {
            auto state = farm(kind);
            auto& e = state.level(DimensionId::overworld).entities.front();
            e.air = -19;
            e.frozen_ticks = 137;
            e.contact = {CreatureDrag::sweet_berry_bush, true};
            fixture::Directory dir;
            const auto path = dir.root / "stuck";
            const auto result = anvil::export_world(state, bundle, path, output);
            require(result && result->entities == 1 && e.contact.frost_modifier, result ? "native state intact" : result.error());
            const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
            e.contact = {};
            require(read && read->state.overworld().entities == state.overworld().entities,
                    read ? "the release region restarts without transient contact" : read.error());
        }
    }
}

CIRCUIT_TEST("a live 769 attacker leaves only HurtByTimestamp after an Anvil round trip") {
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.4", portal_rules);
    fixture::Directory dir;
    const auto input = dir.root / "source";
    auto state = farm(EntityKind::cow);
    auto& cow = state.level(DimensionId::overworld).entities.front();
    cow.tick_count = 400;
    cow.animal().player_credit = 62;
    require(cow.set_animal_attacker({{4, 8}, 362, 362, 0, true, true, false, true}), "a 769 melee source");
    require(anvil::export_world(state, bundle, input, output).has_value(), "save an active cow");
    const auto root = saved(input);
    const auto& tag = root.find("Entities")->items().at(0);
    require(tag.find("HurtByTimestamp") && *tag.find("HurtByTimestamp") == Tag::int_(362) &&
            !tag.find("last_hurt_by_player") && !tag.find("last_hurt_by_player_memory_time") &&
            !tag.find("last_hurt_by_mob") && !tag.find("ticks_since_last_hurt_by_mob"),
            "a 769 file has neither UUID nor a remaining credit field");
    auto result = anvil::import_world(input, bundle, {.entity_namespace = realm});
    require(result.has_value(), "reload the cow");
    const auto& restored = result->state.overworld().entities.front();
    require(!restored.animal().player_credit &&
            restored.animal_attacker() == circuit::gameplay::AnimalAttacker{.mob_stamp = 362},
            "the interrupted award cannot be claimed after a cold import");
}

} // namespace
