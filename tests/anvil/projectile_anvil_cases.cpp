// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "../../src/server/anvil_seats.hpp"
#include "nested_fixture.hpp"
#include "../../src/server/server_data.hpp"
#include "../../src/server/splash_effects.hpp"
#include <circuit/gameplay/level_random.hpp>
#include <circuit/server/anvil.hpp>
#include <circuit/storage/checkpoint.hpp>

namespace {
using namespace circuit::test;
using circuit::test::nested_fixture::Items;
namespace anvil = circuit::server::anvil;
namespace storage = circuit::storage;
namespace fixture = circuit::test::column_fixture;
namespace fs = std::filesystem;
using fixture::Tag;
using fixture::TagType;
constexpr circuit::entity::Uuid realm{704, 118};
const anvil::ExportOptions output{.expected_entity_namespace = realm};

WorldDump range() {
    WorldDump state;
    state.entity_namespace = realm;
    state.next_entity_id = 1;
    state.time = 711;
    state.level(DimensionId::overworld).chunks.push_back({.pos = {0, 0}});
    return state;
}

Entity& projectile(WorldDump& state, EntityKind kind) {
    auto& e = state.level(DimensionId::overworld).entities.emplace_back(kind);
    e.assign_spawn_id({state.next_entity_id++});
    e.uuid = {0x401122337799aabbULL, 0x9384558800000000ULL | e.id.value};
    e.position = {4.5, -58.5, 3.5};
    e.velocity = {-.01, .0125, 1.6125};
    e.last_tick = state.time;
    e.seeded = true;
    e.own_random = circuit::gameplay::LevelRandom(static_cast<std::int64_t>(e.id.value)).state();
    return e;
}

Entity& rocket(WorldDump& state, const Items& items) {
    auto& e = projectile(state, EntityKind::firework_rocket);
    e.fall_distance = .0625;
    auto& r = e.rocket();
    r.owner = {0x1234abba66779988ULL, 0xf8a39172564b3401ULL};
    r.angled = r.left_owner = true;
    r.yaw = -1.25f;
    r.pitch = .875f;
    r.life = 4;
    r.lifetime = 45;
    r.explosions = 2;
    r.projectile = items.parse("firework_rocket[fireworks={flight_duration:3,explosions:[{shape:burst,colors:[I;1,335577],"
                               "fade_colors:[8,9],has_trail:true,has_twinkle:true},{shape:creeper}]},intangible_projectile={}]");
    r.projectile.count = 2;
    return e;
}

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

const Tag& field(const Tag& tag, std::string_view key) {
    const auto* found = tag.find(key);
    require(found != nullptr, key);
    return *found;
}

CIRCUIT_TEST("player files keep a parrot on the right without a second copy in the region") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        PlayerInventory player;
        player.player = {22,88};
        player.avatar.emplace().position = {12.,65.,12.};
        auto& bird = player.shoulders.emplace_back(EntityKind::parrot);
        player.shoulder_mask = 2;
        bird.uuid = {41,92};
        bird.position = {-40.5,64.,8.5};
        bird.assign_spawn_id({1});
        auto& p = bird.mob().edit_equipped().profile;
        p.attributes = {GearAttribute::speed};
        auto& pet = wildlife::as<wildlife::Parrot>(p);
        pet.owner = player.player;
        pet.variant = 3;
        auto root = Tag::compound();
        require(anvil::players::write_shoulders(player, root, items.bundle, {}) &&
                !root.find("ShoulderEntityLeft"), "only right shoulder is serialized");
        const auto& tag = field(root, "ShoulderEntityRight");
        require(field(tag,"id") == Tag::string("minecraft:parrot") && field(tag,"Variant") == Tag::int_(3),
                "embedded entity kind and color");
        auto loaded = player;
        loaded.shoulder_mask = 0;
        loaded.shoulders.clear();
        require(anvil::players::read_shoulders(loaded, root, items.bundle, {}) && loaded.shoulder_mask == 2 &&
                loaded.shoulders.front().uuid == bird.uuid && loaded.shoulders.front().position == bird.position,
                "the saved position is not required to be in the player's current column");
        auto collision = root;
        collision.set("ShoulderEntityLeft", tag);
        loaded.shoulder_mask = 0;
        loaded.shoulders.clear();
        require(!anvil::players::read_shoulders(loaded, collision, items.bundle, {}), "one bird cannot ride twice");
    }
}

CIRCUIT_TEST("Anvil preserves wild actors, identities, variant tags, age and both position layouts") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        const auto& bundle = items.bundle;
        const bool modern = bundle.protocol == 772;
        auto state = range();
        for (unsigned i = 0; i < 21; ++i) {
            const auto kind = static_cast<EntityKind>(std::to_underlying(EntityKind::bat) + i);
            auto& actor = projectile(state, kind);
            actor.velocity = {};
            actor.position = {1.5 + 2. * (i % 7), -57., 2.5 + 3. * (i / 7)};
            auto& p = actor.mob().edit_equipped().profile;
            p.attributes = {GearAttribute::speed};
            if (kind == EntityKind::turtle) {
                auto& t = wildlife::as<wildlife::Turtle>(p);
                t.home = {4, 62, 15};
                t.egg = true;
                if (!modern) t.travel = {92, 11, -284};
            }
            if (kind == EntityKind::wolf) {
                auto& w = wildlife::as<wildlife::Wolf>(p);
                w.variant = 1;
                w.collar = 7;
                w.owner = {123, 456};
                if (modern) w.voice = 0;
            }
            if (kind == EntityKind::fox) {
                auto& fox = wildlife::as<wildlife::Fox>(p);
                fox.trusted = {55, 91};
                fox.second = {14, 98};
                fox.snow = fox.crouching = true;
            }
            if (kind == EntityKind::panda) {
                auto& panda = wildlife::as<wildlife::Panda>(p);
                panda.main = 4;
                panda.hidden = 5;
            }
            if (kind == EntityKind::rabbit) {
                auto& rabbit = wildlife::as<wildlife::Rabbit>(p);
                rabbit.variant = 99;
                rabbit.carrot_ticks = 37;
            }
            if (kind == EntityKind::wandering_trader) {
                auto& offer = actor.edit_resident().profile.offers.emplace_back();
                offer.buy = {items::emerald,3};
                offer.sell = {items::podzol,3};
                offer.max_uses = 6;
                offer.uses = 4;
                offer.price_multiplier = .05f;
                wildlife::as<wildlife::WanderingTrader>(p).despawn = 1800;
            }
            if (kind == EntityKind::sniffer) {
                auto& nose = wildlife::as<wildlife::Sniffer>(p);
                nose.cooldown = 9497;
                nose.explored = {{DimensionId::overworld,{5,-61,5}}, {DimensionId::the_nether,{5,70,-4}}};
            }
            if (kind == EntityKind::polar_bear) {
                auto& bear = wildlife::as<wildlife::PolarBear>(p);
                bear.anger = 380;
                bear.angry_at = {11, 29};
            }
            if (kind == EntityKind::tadpole) p.age = 1700;
            if (kind == EntityKind::armadillo) {
                auto& shell = wildlife::as<wildlife::Armadillo>(p);
                shell.state = 3;
                shell.danger = 29;
                shell.gaze = 113;
            }
            if (kind == EntityKind::goat) {
                auto& goat = wildlife::as<wildlife::Goat>(p);
                goat.left = false;
                goat.ram = 449;
                goat.jump = 556;
                goat.screaming = true;
            }
            if (kind == EntityKind::mooshroom) wildlife::as<wildlife::Mooshroom>(p) = {{}, true, 6, 180};
        }
        fixture::Directory dir;
        const auto path = dir.root / "fauna";
        state.traders.delay = 22800;
        state.traders.chance = 50;
        state.traders.last = state.overworld().entities.at(20).uuid;
        const auto written = anvil::export_world(state, bundle, path, output);
        require(written && written->entities == 21, written ? "all wild actors" : written.error());
        const auto root = saved(path);
        const auto& list = field(root, "Entities").items();
        const auto& wolf = list.at(2);
        const auto& turtle = list.at(4);
        const auto& stock = field(field(list.at(20),"Offers"),"Recipes").items();
        require(!list.at(20).find("VillagerData") && stock.size() == 1 &&
                field(stock[0],"uses") == Tag::int_(4) && field(stock[0],"maxUses") == Tag::int_(6),
                "a trader has saved stock without a profession or career");
        const auto& memories = field(field(list.at(19),"Brain"),"memories");
        const auto& sites = field(field(memories,"minecraft:sniffer_explored_positions"),"value");
        require(field(field(memories,"minecraft:sniff_cooldown"),"ttl") == Tag::long_(9497) &&
                sites.items().size() == 2 && field(sites.items()[0],"pos") == Tag::int_array({5,-61,5}) &&
                field(sites.items()[1],"dimension") == Tag::string("minecraft:the_nether"),
                "dig history keeps ordering and dimension identity");
        require(field(list.at(14),"HiddenGene") == Tag::string("weak") &&
                field(list.at(15),"Trusted").items().size() == 2 &&
                field(list.at(16),"MoreCarrotTicks") == Tag::int_(37) &&
                field(list.at(17),"AngerTime") == Tag::int_(380),
                "gene pair, two trust slots, carrot cooldown and persistent anger");
        require(field(wolf, "variant") == Tag::string("minecraft:black") && bool(wolf.find("sound_variant")) == modern &&
                field(turtle, modern ? "has_egg" : "HasEgg") == Tag::boolean(true) &&
                bool(turtle.find("TravelPosZ")) != modern && bool(turtle.find("home_pos")) == modern,
                "release-specific wild fields");
        const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
        require(read && read->report.unsupported.empty() && read->state.overworld().entities.size() == 21,
                read ? "all records supported" : read.error());
        require(read->state.traders == state.traders,"trader delay, probability and UUID survive level.dat");
        for (const auto& actor : read->state.overworld().entities) {
            const auto i = std::to_underlying(actor.kind) - std::to_underlying(EntityKind::bat);
            const auto& old = state.overworld().entities.at(i);
            if (actor.kind == EntityKind::wandering_trader)
                require(actor.resident() == old.resident(), "stock and remaining uses survive region import");
            require(old.uuid == actor.uuid && actor.mob().equipped().profile == old.mob().equipped().profile,
                    "typed wildlife state survives export and import");
        }
    }
}

CIRCUIT_TEST("phantom anchors use legacy coordinates or a modern array and preserve the raised attack base") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        const auto& bundle = items.bundle;
        const bool modern = bundle.protocol == 772;
        auto state = range();
        auto& actor = projectile(state, EntityKind::phantom);
        actor.position = {4.5, -53., 3.5};
        actor.velocity = {};
        auto& p = actor.mob().edit_equipped().profile;
        p.attributes = {GearAttribute::damage, GearAttribute::speed};
        std::get<PhantomData>(p.data) = {BlockPos{4, 56, 12}, 4};
        fixture::Directory dir;
        const auto path = dir.root / "flight";
        const auto written = anvil::export_world(state, bundle, path, output);
        require(written && written->entities == 1, written ? "one phantom" : written.error());
        const auto root = saved(path);
        const auto& record = field(root, "Entities").items().at(0);
        require(field(record, modern ? "size" : "Size") == Tag::int_(4) &&
                field(field(record, "attributes").items().front(), "base") == Tag::double_(10.),
                "size and attack");
        if (modern)
            require(!record.find("AX") && field(record, "anchor_pos") == Tag::int_array({4, 56, 12}), "modern anchor");
        else require(!record.find("anchor_pos") && field(record, "AX") == Tag::int_(4) &&
                     field(record, "AY") == Tag::int_(56) && field(record, "AZ") == Tag::int_(12), "legacy anchor");
        const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
        require(read && read->report.unsupported.empty() && read->state.overworld().entities.size() == 1 &&
                read->state.overworld().entities.front().mob().equipped().profile == p,
                read ? "round trip phantom" : read.error());
    }
}

CIRCUIT_TEST("only modern elder guardians store their home and radius in Anvil") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        const auto& bundle = items.bundle;
        const bool modern = bundle.protocol == 772;
        auto state = range();
        auto& actor = projectile(state, EntityKind::elder_guardian);
        actor.position = {4.5, -58., 3.5};
        actor.velocity = {};
        auto& p = actor.mob().edit_equipped().profile;
        p.attributes = {GearAttribute::speed};
        auto& home = std::get<ElderHome>(p.data);
        home = {BlockPos{4, 90, -7}, modern ? 9 : 16};
        fixture::Directory dir;
        const auto path = dir.root / "reef";
        const auto written = anvil::export_world(state, bundle, path, output);
        require(written && written->entities == 1, written ? "one guardian" : written.error());
        const auto root = saved(path);
        const auto& record = field(root, "Entities").items().at(0);
        if (modern)
            require(field(record, "home_radius") == Tag::int_(9) &&
                    field(record, "home_pos") == Tag::int_array({4, 90, -7}), "explicit home");
        else require(!record.find("home_radius") && !record.find("home_pos"), "legacy home is transient");
        const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
        require(read && read->report.unsupported.empty() && read->state.overworld().entities.size() == 1,
                read ? "round trip guardian" : read.error());
        const auto& profile = read->state.overworld().entities.front().mob().equipped().profile;
        require(std::get<ElderHome>(profile.data) == (modern ? home : ElderHome{}), "home survives only on 772");
    }
}

CIRCUIT_TEST("Anvil distinguishes a fresh closed shulker from the covered armor modifier") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        const auto& bundle = items.bundle;
        auto state = range();
        for (bool armored : {false, true}) {
            auto& e = projectile(state, EntityKind::shulker);
            e.position = {armored ? 6.5 : 4.5, -58., 3.5};
            e.velocity = {};
            auto& p = e.mob().edit_equipped().profile;
            p.attributes = {GearAttribute::speed};
            if (armored) p.attributes.insert(p.attributes.begin(), GearAttribute::armor);
            std::get<ShulkerData>(p.data) = {5, 0, 6, armored};
        }
        fixture::Directory dir;
        const auto path = dir.root / "shell";
        const auto written = anvil::export_world(state, bundle, path, output);
        require(written && written->entities == 2, written ? "two shulkers" : written.error());
        const auto root = saved(path);
        const auto& list = field(root, "Entities").items();
        const auto& first = field(list.at(0), "attributes").items();
        const auto& second = field(list.at(1), "attributes").items();
        require(first.size() == 1 && second.size() == 2, "do not infer armor from Peek");
        const auto& mod = field(second.front(), "modifiers").items().at(0);
        require(field(mod, "id") == Tag::string("minecraft:covered") &&
                field(mod, "operation") == Tag::string("add_value") && field(mod, "amount") == Tag::double_(20.),
                "vanilla covered modifier");
        const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
        require(read && read->report.unsupported.empty() && read->state.overworld().entities.size() == 2,
                read ? "round trip shulkers" : read.error());
        for (int index : {0, 1})
            require(read->state.overworld().entities.at(index).mob().equipped().profile ==
                    state.overworld().entities.at(index).mob().equipped().profile, "preserve visible shell and armor");
    }
}

CIRCUIT_TEST("Anvil wind charges preserve acceleration without synthesizing fireball data") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        const auto& bundle = items.bundle;
        auto state = range();
        for (auto type : {EntityKind::wind_charge, EntityKind::breeze_wind_charge, EntityKind::llama_spit,
                          EntityKind::wither_skull, EntityKind::shulker_bullet}) {
            auto& shot = projectile(state, type);
            auto& f = shot.fireball();
            if (type != EntityKind::breeze_wind_charge) f.owner = {11, 22};
            f.left_owner = f.launched = true;
            f.acceleration = type == EntityKind::breeze_wind_charge ? .5 : 0.;
            if (type == EntityKind::wither_skull) f.power = 1;
            if (type == EntityKind::shulker_bullet) f.guidance.edit() = {{31,72}, {.2, -.14, .5}, 11, 2};
            f.fire = bundle.protocol == 769 ? -1 : 0;
        }
        fixture::Directory dir;
        const auto path = dir.root / "wind";
        const auto written = anvil::export_world(state, bundle, path, output);
        require(written && written->entities == 5, written ? "directional projectiles" : written.error());
        const auto root = saved(path);
        const auto& list = field(root, "Entities").items();
        for (const auto& nbt : list)
            require(!nbt.find("Item") && !nbt.find("ExplosionPower"), "wind fields are independent of fireballs");
        const auto& bullet = list.at(4);
        require(field(list.at(3), "dangerous") == Tag::boolean(true) && !bullet.find("acceleration_power") &&
                field(bullet, "Dir") == (bundle.protocol == 769 ? Tag::int_(2) : Tag::byte(2)) &&
                field(bullet, "Steps") == Tag::int_(11) && field(bullet, "TYD") == Tag::double_(-.14) &&
                bullet.find("Target"), "guided projectile fields and the two direction types");
        require(!list.at(2).find("acceleration_power") && list.at(2).find("Owner"),
                "llama spit carries an owner but no acceleration field");
        require(field(list.at(0), "acceleration_power") == Tag::double_(0.) &&
                field(list.at(1), "acceleration_power") == Tag::double_(.5), "acceleration type");
        const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
        require(read && read->report.unsupported.empty() && read->state.overworld().entities == state.overworld().entities,
                read ? "all five cold projectile records" : read.error());
    }
}

CIRCUIT_TEST("Anvil fireballs and bottled dragon clouds retain their complete release-specific payloads") {
    using circuit::gameplay::DragonCloud;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        const auto& bundle = items.bundle;
        auto state = range();
        const circuit::entity::Uuid owner{0x2222111133336666ULL, 0x9177834525432100ULL};
        for (auto type : {EntityKind::dragon_fireball, EntityKind::small_fireball, EntityKind::fireball}) {
            auto& shot = projectile(state, type);
            auto& f = shot.fireball();
            f.owner = owner;
            f.left_owner = f.launched = true;
            f.pitch = -9.f;
            f.yaw = -190.5f;
            f.acceleration = .05;
            if (type == EntityKind::small_fireball) {
                f.item = items.parse("diamond");
                f.no_gravity = f.invulnerable = f.silent = true;
                f.fire = 20;
                require(shot.set_projectile_tags(circuit::gameplay::EntityTags::make({"a", "b"}).value()), "flight tags");
            } else if (type == EntityKind::fireball) {
                f.power = 5;
                f.glowing = true;
                f.fire = 15;
            } else if (bundle.protocol == 769) f.fire = -1;
        }
        for (auto mode : {DragonCloud::impact, DragonCloud::perched, DragonCloud::impact}) {
            auto& body = projectile(state, EntityKind::area_effect_cloud);
            body.velocity = {};
            auto& cloud = body.area_cloud();
            cloud.dragon_mode = mode;
            if (body.id.value != 6) cloud.dragon_owner = owner;
            cloud.age = body.id.value == 6 ? 3 : 25;
            cloud.radius = body.id.value == 4 ? 3.04f : 0.f;
        }
        fixture::Directory dir;
        const auto path = dir.root / "world";
        const auto written = anvil::export_world(state, bundle, path, output);
        require(written && written->entities == 6, written ? "six directional records" : written.error());
        const auto root = saved(path);
        const auto& list = field(root, "Entities").items();
        require(!list.at(0).find("Item") && field(list.at(1), "acceleration_power") == Tag::double_(.05) &&
                field(list.at(2), "ExplosionPower") == Tag::byte(5), "distinct fireball schemas");
        const auto& breath = list.at(3);
        require(!breath.find("HasBeenShot") && field(breath, "RadiusPerTick") == Tag::float_(4.f / 600.f) &&
                field(breath, "Duration") == Tag::int_(600) && field(list.at(4), "Duration") == Tag::int_(200) &&
                field(list.at(5), "Radius") == Tag::float_(0.f) && !list.at(5).find("Owner"), "cloud state");
        const bool older = bundle.protocol == 769;
        require(field(field(breath, older ? "Particle" : "custom_particle"), "type") == Tag::string("minecraft:dragon_breath") &&
                (older ? !breath.find("potion_duration_scale") : field(breath, "potion_duration_scale") == Tag::float_(.25f)),
                "dragon breath particle and duration multiplier");
        const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
        require(read && read->report.unsupported.empty() && read->state.overworld().entities == state.overworld().entities,
                read ? "directional identity and payload" : read.error());
        const auto copy = dir.root / "copy";
        require(anvil::export_world(read->state, bundle, copy, output).has_value() && saved(copy) == root, "resave");
        for (auto i : {0, 1, 2, 3, 4, 5}) {
            auto changed = list.at(i);
            if (i == 0) changed.set("Item", field(list.at(1), "Item"));
            if (i == 1) changed.set("acceleration_power", Tag::float_(.05f));
            if (i == 2) changed.set("ExplosionPower", Tag::byte(9));
            if (i == 3) changed.set("RadiusOnUse", Tag::float_(.5f));
            if (i == 4) changed.set("potion_contents", Tag::compound());
            if (i == 5) changed.set("Radius", Tag::float_(-1.f));
            auto actors = Tag::list(TagType::compound);
            actors.push(std::move(changed));
            replace(copy, root, std::move(actors));
            const auto bad = anvil::import_world(copy, bundle, {.entity_namespace = realm});
            require(!bad || !bad->report.unsupported.empty(), "unsupported fireball or cloud state");
        }
    }
}

CIRCUIT_TEST("Anvil End crystals use release-specific fire and fall fields and optional beam_target") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        const auto& bundle = items.bundle;
        auto state = range();
        auto& body = projectile(state, EntityKind::end_crystal);
        body.crystal() = {BlockPos{-3, 7, 1}, -0.f, -3.f, false, true};
        body.fall_distance = .0625;
        projectile(state, EntityKind::end_crystal);
        fixture::Directory dir;
        const auto path = dir.root / "world";
        const auto written = anvil::export_world(state, bundle, path, output);
        require(written && written->entities == 2, written ? "two crystals" : written.error());
        const auto root = saved(path);
        const auto& all = field(root, "Entities").items();
        const auto& first = all.at(0);
        require(field(first, "ShowBottom") == Tag::boolean(false) && field(first, "Invulnerable") == Tag::boolean(true) &&
                field(first, "beam_target") == Tag::int_array({-3, 7, 1}) && !all.at(1).find("beam_target") &&
                field(first, "Fire") == Tag::short_(bundle.protocol == 769 ? -1 : 0), "crystal presentation");
        require(bundle.protocol == 769 ? field(first, "FallDistance") == Tag::float_(.0625f)
                                       : field(first, "fall_distance") == Tag::double_(.0625), "crystal fall distance");
        const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
        require(read && read->report.unsupported.empty() && read->state.overworld().entities == state.overworld().entities,
                read ? "crystal identity and payload" : read.error());
        const auto copy = dir.root / "copy";
        require(anvil::export_world(read->state, bundle, copy, output).has_value() && saved(copy) == root, "resave");
        auto malformed = first;
        malformed.set("beam_target", Tag::int_array({1, 2}));
        auto actors = Tag::list(TagType::compound);
        actors.push(std::move(malformed));
        replace(copy, root, std::move(actors));
        const auto rejected = anvil::import_world(copy, bundle, {.entity_namespace = realm});
        require(!rejected || !rejected->report.unsupported.empty(), "do not silently erase an invalid beam");
    }
}

CIRCUIT_TEST("Anvil rockets survive a cold load with their rolled fuse, owner and full carried stack") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        const auto& bundle = items.bundle;
        auto state = range();
        rocket(state, items);
        auto& fresh = rocket(state, items).rocket();
        fresh.life = 0;
        fresh.lifetime = 11;
        fresh.left_owner = false;
        fresh.explosions = 0;
        fresh.projectile = items.parse("firework_rocket[!fireworks]");
        fresh.projectile.count = 99;
        auto& high = rocket(state, items);
        high.position.y = 6000;
        auto& dispenser = high.rocket();
        dispenser.owner = {};
        dispenser.projectile = items.parse("firework_rocket[fireworks={flight_duration:255}]");
        dispenser.explosions = 0;
        dispenser.life = dispenser.lifetime = 2566;
        auto& hand = rocket(state, items).rocket();
        hand.angled = false;
        hand.lifetime = 27;
        hand.projectile = items.parse("firework_rocket");
        hand.projectile.count = 3;
        hand.explosions = 0;
        fixture::Directory dir;
        const auto path = dir.root / "world";
        const auto written = anvil::export_world(state, bundle, path, output);
        require(written && written->entities == 4, written ? "four rockets" : written.error());
        const auto root = saved(path);
        const auto& all = field(root, "Entities").items();
        const auto& first = all.at(0);
        require(field(first, "LifeTime") == Tag::int_(45) && field(first, "Life") == Tag::int_(4) &&
                field(first, "HasBeenShot") == Tag::boolean(true) && field(first, "LeftOwner") == Tag::boolean(true) &&
                field(first, "ShotAtAngle") == Tag::boolean(true) && field(first, "Owner").type() == TagType::int_array &&
                field(first, "Fire") == Tag::short_(bundle.protocol == 769 ? -1 : 0), "stored launch state");
        require(bundle.protocol == 769 ? field(first, "FallDistance") == Tag::float_(.0625f)
                                       : field(first, "fall_distance") == Tag::double_(.0625), "release fall distance");
        const auto& carried = field(first, "FireworksItem");
        const auto& parts = field(carried, "components");
        const auto& stars = field(field(parts, "minecraft:fireworks"), "explosions").items();
        require(field(carried, "count") == Tag::int_(2) && field(parts, "minecraft:intangible_projectile") == Tag::compound() &&
                stars.size() == 2 && field(stars.at(0), "colors").type() == (bundle.protocol == 769 ? TagType::int_array : TagType::list),
                "versioned rocket with two ordered bursts");
        require(!all.at(1).find("LeftOwner") && field(all.at(1), "HasBeenShot") == Tag::boolean(false) &&
                field(field(all.at(1), "FireworksItem"), "count") == Tag::int_(99) && !all.at(2).find("Owner") &&
                field(all.at(3), "ShotAtAngle") == Tag::boolean(false), "fresh, dispensed and hand-launched rockets");
        const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
        require(read && read->report.unsupported.empty() && read->state.overworld().entities == state.overworld().entities,
                read ? "all payloads and logical import streams" : read.error());
        const auto copy = dir.root / "copy";
        require(anvil::export_world(read->state, bundle, copy, output).has_value() && saved(copy) == root, "immediate resave");
        const storage::Checkpoint cp{version, std::string(portal_rules), 0, read->state, {}};
        require(storage::decode_checkpoint(storage::encode_checkpoint(cp)) == cp, "imported fuses remain exact in checkpoints");
    }
}

CIRCUIT_TEST("Anvil rockets launched while gliding resume free flight after a cold start") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        auto state = range();
        auto& e = rocket(state, items);
        e.velocity = {0, -.125, 1.35};
        auto& r = e.rocket();
        r.angled = r.left_owner = false;
        r.attached = true;
        r.life = 2;
        fixture::Directory dir;
        const auto path = dir.root / "boost";
        const auto out = anvil::export_world(state, items.bundle, path, output);
        require(out && out->entities == 1 && r.attached, out ? "export keeps the running link intact" : out.error());
        const auto read = anvil::import_world(path, items.bundle, {.entity_namespace = realm});
        r.attached = false;
        require(read && read->report.unsupported.empty() && read->state.overworld().entities == state.overworld().entities,
                read ? "only the in-memory owner attachment expires" : read.error());
    }
}

CIRCUIT_TEST("Anvil rockets reject unsupported launch fields and incompatible stacks before publishing") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        const auto& bundle = items.bundle;
        const Items foreign(bundle.protocol == 769 ? "java-1.21.8" : "java-1.21.4");
        const auto& previous = **BundleRegistry::select_for_replay(version, player_rules);
        auto state = range();
        rocket(state, items);
        fixture::Directory dir;
        const auto path = dir.root / "world";
        require(anvil::export_world(state, bundle, path, output).has_value(), "create a source");
        require(!anvil::import_world(path, bundle) && !anvil::import_world(path, previous, {.entity_namespace = realm}) &&
                !anvil::import_world(path, foreign.bundle, {.entity_namespace = realm}), "identity and release gate");
        const auto root = saved(path);
        const auto& good = field(root, "Entities").items().at(0);
        const auto reject = [&](std::string key, Tag value) {
            auto bad = good;
            bad.set("UUID", Tag::int_array({0, 0, 0, 82}));
            bad.set(std::move(key), std::move(value));
            auto entries = Tag::list(TagType::compound);
            entries.push(std::move(bad));
            entries.push(good);
            replace(path, root, std::move(entries));
            require(!anvil::import_world(path, bundle, {.entity_namespace = realm}), "reject the whole unsupported record");
            const auto loose = anvil::import_world(path, bundle, {.unsupported = anvil::Unsupported::substitute,
                                                               .entity_namespace = realm});
            const auto wrong_count = loose && loose->report.unsupported.contains("item count 100");
            require(loose && loose->report.losses.size() == 1 &&
                    (wrong_count ? loose->state.overworld().entities.size() == 2 :
                     loose->report.unsupported.contains("unsupported firework rocket") && loose->state.next_entity_id == 2 &&
                         loose->state.overworld().entities == state.overworld().entities),
                    "one counted omission keeps the next identity and stream stable");
        };
        reject("HasBeenShot", Tag::boolean(false));
        reject("Life", Tag::short_(4));
        reject("LifeTime", Tag::int_(3));
        reject("Owner", Tag::int_array({0, 0, 0, 0}));
        reject("NoGravity", Tag::boolean(true));
        auto bad_item = field(good, "FireworksItem");
        bad_item.set("count", Tag::int_(100));
        reject("FireworksItem", std::move(bad_item));
        const auto target = dir.root / "refused";
        require(!anvil::export_world(state, previous, target, output) && !anvil::export_world(state, foreign.bundle, target, output),
                "reject old rules and a foreign component patch");
        auto& e = state.level(DimensionId::overworld).entities.front();
        const auto& shape = bundle.shape(DimensionId::overworld);
        const auto height = e.position.y;
        e.position.y = shape.min_y + shape.height + 4096.0 + e.rocket_ascent();
        require(!anvil::export_world(state, bundle, target, output), "a short flight cannot claim excess altitude");
        e.position.y = height;
        ++e.rocket().explosions;
        require(!anvil::export_world(state, bundle, target, output), "cached burst count must match the item");
        --e.rocket().explosions;
        e.rocket().projectile = foreign.parse("firework_rocket[fireworks={explosions:[{shape:burst},{shape:burst}]}]");
        require(!anvil::export_world(state, bundle, target, output) && !fs::exists(target), "no partial export");
    }
}

Entity& bolt(WorldDump& state, const Items& items) {
    auto& e = projectile(state, EntityKind::arrow);
    auto& shot = e.arrow().shot.emplace();
    shot.owner = {0x1234abba66779988ULL, 0xf8a39172564b3401ULL};
    shot.critical = true;
    shot.yaw = -.25f;
    shot.pitch = 3.5f;
    shot.weapon = items.parse("crossbow[damage=7]");
    shot.has_origin = true;
    return e;
}

CIRCUIT_TEST("Anvil recovers mob arrow damage, shared absent owner and ordinary potion ammunition") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        const auto& bundle = items.bundle;
        auto state = range();
        constexpr circuit::entity::Uuid mob{0xe123456789abcdefULL, 0x928476543210fedcULL};
        constexpr double first = 2.0627759286389193;
        for (auto damage : {first, 2.3762897512739776, 2.2447642256821814}) {
            auto& e = projectile(state, EntityKind::arrow);
            auto& shot = e.arrow().shot.emplace();
            shot.set_mob_owner(mob);
            shot.has_origin = shot.pickup_disabled = true;
            shot.left_owner = shot.launched = damage != first;
            shot.weapon = items.parse("bow[damage=17]");
            if (e.id.value == 2) shot.projectile = items.parse("arrow[potion_contents={custom_effects:[{id:slowness,duration:600}]}]");
            if (e.id.value == 3) shot.projectile = items.parse("arrow[potion_contents={custom_effects:[{id:poison,duration:100}]}]");
            require(e.set_arrow_damage(damage), "base damage recorded before the first tick");
        }
        fixture::Directory dir;
        const auto path = dir.root / "source";
        const auto published = anvil::export_world(state, bundle, path, output);
        require(published && published->entities == 3, published ? "three arrows" : published.error());
        const auto root = saved(path);
        const auto& rows = field(root, "Entities").items();
        const auto& actor = rows.front();
        require(field(actor, "damage") == Tag::double_(first) && field(actor, "pickup") == Tag::byte(0) &&
                field(actor, "HasBeenShot") == Tag::boolean(false) &&
                field(actor, "Owner") == field(rows[1], "Owner") && field(actor, "Owner") == field(rows[2], "Owner"),
                "a fresh shot and two flying shots share a mob UUID");
        for (unsigned i : {1, 2}) {
            const auto& stack = field(rows[i], "item");
            const auto& contents = field(field(stack, "components"), "minecraft:potion_contents");
            const auto& effect = field(contents, "custom_effects").items().at(0);
            require(field(stack, "id") == Tag::string("minecraft:arrow") &&
                    field(effect, "duration") == Tag::int_(i == 1 ? 600 : 100) &&
                    field(effect, "show_icon") == Tag::boolean(true), "saved variant stack unchanged");
        }
        const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
        require(read && read->state.overworld().entities == state.overworld().entities,
                read ? "recover exact doubles and ownership" : read.error());
        const storage::Checkpoint cp{version, std::string(portal_rules), 0, read->state, {}};
        require(storage::decode_checkpoint(storage::encode_checkpoint(cp)) == cp, "marker 137 after an official import");
        const auto copy = dir.root / "copy";
        require(anvil::export_world(read->state, bundle, copy, output).has_value() && saved(copy) == root, "second cold save");
        const auto reject = [&](std::string name, Tag value) {
            auto bad = actor;
            bad.set(std::move(name), std::move(value));
            auto list = Tag::list(TagType::compound);
            list.push(std::move(bad));
            replace(path, root, std::move(list));
            require(!anvil::import_world(path, bundle, {.entity_namespace = realm}), "no reinterpretation as a player arrow");
        };
        reject("damage", Tag::double_(-1.0));
        reject("damage", Tag::double_(1025.0));
        reject("damage", Tag::float_(2.f));
        reject("pickup", Tag::byte(1));
        reject("Owner", field(actor, "UUID"));
        state.players.emplace_back().player = {mob.high, mob.low};
        const auto invalid = dir.root / "alias";
        require(!anvil::export_world(state, bundle, invalid, output) && !fs::exists(invalid),
                "a saved player cannot own an arrow recorded as a mob shot");
    }
}

CIRCUIT_TEST("Anvil keeps airborne crossbow ammunition, pickup mode and launch state across a checkpoint") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        const auto& bundle = items.bundle;
        auto state = range();
        bolt(state, items);
        auto& spectral = *bolt(state, items).arrow().shot;
        spectral.projectile = items.parse("spectral_arrow[intangible_projectile={}]");
        spectral.creative_only = spectral.launched = spectral.left_owner = true;
        spectral.pierce = 2;
        auto& potion = *bolt(state, items).arrow().shot;
        potion.projectile = items.parse("tipped_arrow[potion_contents={potion:poison,custom_color:34512}]");
        potion.launched = potion.left_owner = true;
        auto& stone = *bolt(state, items).arrow().shot;
        stone.projectile = items.parse("stone[intangible_projectile={}]");
        stone.creative_only = true;
        fixture::Directory dir;
        const auto path = dir.root / "world";
        const auto out = anvil::export_world(state, bundle, path, output);
        require(out && out->entities == 4, out ? "four arrows" : out.error());
        const auto root = saved(path);
        const auto& rows = field(root, "Entities").items();
        const auto& first = rows.at(0);
        require(field(first, "id") == Tag::string("minecraft:arrow") && field(first, "damage") == Tag::double_(2) &&
                field(first, "life") == Tag::short_(0) && field(first, "HasBeenShot") == Tag::boolean(false) &&
                !first.find("LeftOwner") && field(first, "pickup") == Tag::byte(1) &&
                field(first, "SoundEvent") == Tag::string("minecraft:item.crossbow.hit") &&
                field(field(field(first, "weapon"), "components"), "minecraft:damage") == Tag::int_(7),
                "new arrow with pre-shot weapon wear");
        const auto& glow = rows.at(1);
        require(field(glow, "id") == Tag::string("minecraft:spectral_arrow") && field(glow, "Duration") == Tag::int_(200) &&
                field(glow, "pickup") == Tag::byte(2) && field(glow, "PierceLevel") == Tag::byte(2) &&
                field(glow, "LeftOwner") == Tag::boolean(true) && field(glow, "HasBeenShot") == Tag::boolean(true),
                "spectral entity and pickup restriction");
        require(field(field(rows.at(2), "item"), "id") == Tag::string("minecraft:tipped_arrow") &&
                field(field(rows.at(3), "item"), "id") == Tag::string("minecraft:stone"), "carried ammunition identities");
        const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
        require(read && read->state.overworld().entities == state.overworld().entities,
                read ? "full weapon and ammunition payloads" : read.error());
        const storage::Checkpoint cp{version, std::string(portal_rules), 0, read->state, {}};
        require(storage::decode_checkpoint(storage::encode_checkpoint(cp)) == cp, "crossbow checkpoint");
        const auto copy = dir.root / "copy";
        require(anvil::export_world(read->state, bundle, copy, output).has_value() && saved(copy) == root, "arrow resave");
    }
}

CIRCUIT_TEST("Anvil crossbow weapon enchantments recover Power and Punch and keep all eight piercing bits") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        const auto& bundle = items.bundle;
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = circuit::server::load_server_data(bundle, {jar, {}}).value();
        const std::string levels = "{flame:1,power:3,punch:2,piercing:255}";
        const auto text = "crossbow[damage=8,enchantments=" + (bundle.protocol == 769 ? "{levels:" + levels + "}" : levels) + "]";
        const auto weapon = circuit::server::item_argument(text, items.tables, items.codec, data.components);
        require(weapon && weapon->consumed == text.size(), text);
        auto state = range();
        auto& a = bolt(state, items).arrow();
        a.fire = 1996;
        auto& shot = *a.shot;
        shot.launched = shot.left_owner = true;
        shot.weapon = weapon->stack;
        shot.pierce = 255;
        shot.power = 3;
        shot.punch = 2;
        fixture::Directory dir;
        const auto path = dir.root / "world";
        const anvil::ExportOptions options{.components = data.components, .expected_entity_namespace = realm};
        const auto out = anvil::export_world(state, bundle, path, options);
        require(out && out->entities == 1, out ? "one arrow" : out.error());
        const auto root = saved(path);
        const auto& actor = field(root, "Entities").items().at(0);
        require(field(actor, "PierceLevel") == Tag::byte(-1) && field(actor, "Fire") == Tag::short_(1996),
                "signed piercing byte and remaining fire ticks");
        const auto read = anvil::import_world(path, bundle, {.components = data.components, .entity_namespace = realm});
        require(read && read->state.overworld().entities == state.overworld().entities,
                read ? "weapon levels and unswapped piercing bits" : read.error());
        shot.punch = 1;
        require(!anvil::export_world(state, bundle, dir.root / "changed", options), "the weapon must explain both cached levels");
    }
}

CIRCUIT_TEST("Anvil keeps bow and crossbow launch history through covering, detachment and a second impact") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        const auto& bundle = items.bundle;
        auto state = range();
        auto& fresh = *bolt(state, items).arrow().shot;
        fresh.weapon = items.parse("bow[damage=383]");
        fresh.projectile = items.parse("arrow[intangible_projectile={}]");
        fresh.creative_only = true;
        auto& covered = bolt(state, items);
        covered.arrow().in_ground = true;
        covered.arrow().life = 1;
        covered.arrow().shot->pierce = 2;
        if (bundle.protocol == 772) covered.velocity = {};
        auto& freed = *bolt(state, items).arrow().shot;
        freed.launched = true;
        freed.critical = false;
        freed.shake = 4;
        freed.extinguished = bundle.protocol == 769;
        freed.last_impact = blocks::repeater(Direction::east, 3);
        auto& landed = bolt(state, items).arrow();
        landed.in_ground = true;
        landed.life = 27;
        landed.fire = 1997;
        landed.shot->weapon = items.parse("bow[!damage,!max_damage,max_stack_size=16]");
        landed.shot->weapon.count = 3;
        landed.shot->launched = landed.shot->left_owner = true;
        landed.shot->critical = false;
        landed.shot->last_impact = blocks::stone();
        fixture::Directory dir;
        const auto path = dir.root / "range";
        const auto out = anvil::export_world(state, bundle, path, output);
        require(out && out->entities == 4, out ? "four distinct launch states" : out.error());
        const auto root = saved(path);
        const auto& rows = field(root, "Entities").items();
        require(field(rows.at(0), "SoundEvent") == Tag::string("minecraft:entity.arrow.hit") &&
                field(field(field(rows.at(0), "weapon"), "components"), "minecraft:damage") == Tag::int_(383) &&
                field(field(rows.at(0), "item"), "components").find("minecraft:intangible_projectile"),
                "broken bow still records its last shot and intangible ammunition");
        require(!rows.at(1).find("inBlockState") && field(rows.at(1), "inGround") == Tag::boolean(true) &&
                field(rows.at(1), "HasBeenShot") == Tag::boolean(false) && field(rows.at(1), "PierceLevel") == Tag::byte(2),
                "a block can cover a shot before its first flight");
        require(field(rows.at(0), "Fire") == Tag::short_(bundle.protocol == 769 ? -1 : 0) &&
                field(rows.at(2), "Fire") == Tag::short_(0), "initial and extinguished arrow fire values");
        const auto& old = field(rows.at(2), "inBlockState");
        require(!rows.at(2).find("LeftOwner") && field(rows.at(2), "HasBeenShot") == Tag::boolean(true) &&
                field(rows.at(2), "inGround") == Tag::boolean(false) &&
                field(rows.at(2), "SoundEvent") == Tag::string("minecraft:entity.arrow.hit") &&
                field(field(old, "Properties"), "delay") == Tag::string("3"), "detached bolt preserves the last hit");
        require(field(rows.at(3), "life") == Tag::short_(27) && field(rows.at(3), "Fire") == Tag::short_(1997) &&
                field(field(rows.at(3), "weapon"), "count") == Tag::int_(3) &&
                field(field(rows.at(3), "inBlockState"), "Name") == Tag::string("minecraft:stone"),
                "embedded arrow and stackable launching item");
        const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
        require(read && read->state.overworld().entities == state.overworld().entities,
                read ? "all launch states recovered" : read.error());
        const storage::Checkpoint cp{version, std::string(portal_rules), 0, read->state, {}};
        auto restored = storage::decode_checkpoint(storage::encode_checkpoint(cp)).value();
        const auto copy = dir.root / "copy";
        require(restored == cp && anvil::export_world(restored.state, bundle, copy, output) && saved(copy) == root,
                "checkpoint and new cold world retain all arrow fields");
    }
}

CIRCUIT_TEST("Anvil accepts the negative fire counter of a rain-soaked arrow only on 1.21.4") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        const auto& bundle = items.bundle;
        auto state = range();
        auto& arrow = bolt(state, items).arrow();
        arrow.shot->launched = arrow.shot->left_owner = true;
        arrow.fire = -1;
        fixture::Directory dir;
        const auto path = dir.root / "range";
        const auto out = anvil::export_world(state, bundle, path, output);
        if (bundle.protocol == 772) {
            require(!out, "no negative arrow fire in the newer format");
            continue;
        }
        require(out && out->entities == 1, out ? "one arrow" : out.error());
        const auto root = saved(path);
        require(field(field(root, "Entities").items().front(), "Fire") == Tag::short_(-1), "dry fire counter");
        const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
        const auto copy = dir.root / "copy";
        require(read && anvil::export_world(read->state, bundle, copy, output) && saved(copy) == root,
                "the default fire value stays distinct from explicit zero on resave");
        arrow.fire = -2;
        require(!anvil::export_world(state, bundle, dir.root / "invalid", output), "no other negative counter");
    }
}

CIRCUIT_TEST("Anvil keeps rejecting incomplete arrows, embedded arrows and crossbows with pierced targets") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        const auto& bundle = items.bundle;
        fixture::Directory dir;
        const auto path = dir.root / "source";
        auto state = range();
        auto& e = bolt(state, items);
        auto& shot = *e.arrow().shot;
        shot.projectile = items.parse("spectral_arrow");
        shot.pierce = 2;
        require(anvil::export_world(state, bundle, path, output).has_value(), "seed spectral arrow");
        const auto root = saved(path);
        const auto& actor = field(root, "Entities").items().front();
        const auto reject = [&](std::string key, Tag value) {
            auto bad = actor;
            bad.set(std::move(key), std::move(value));
            auto list = Tag::list(TagType::compound);
            list.push(std::move(bad));
            replace(path, root, std::move(list));
            require(!anvil::import_world(path, bundle, {.entity_namespace = realm}), "reject unsupported player arrow");
        };
        reject("Duration", Tag::int_(-2));
        reject("Duration", Tag::short_(201));
        reject("damage", Tag::double_(2.5));
        // Creatures shoot arrows that nobody can pick up, so the same
        // record with this byte names a creature and never a player.
        auto creature = actor;
        creature.set("pickup", Tag::byte(0));
        auto shots = Tag::list(TagType::compound);
        shots.push(std::move(creature));
        replace(path, root, std::move(shots));
        const auto fired = anvil::import_world(path, bundle, {.entity_namespace = realm});
        require(fired && fired->state.overworld().entities.size() == 1, fired ? "one shot" : fired.error());
        const auto& other = *fired->state.overworld().entities.front().arrow().shot;
        require(other.pickup_disabled && other.player_owner() == PlayerKey{} && other.mob_owner() != circuit::entity::Uuid{}, "a creature's arrow has no player owner");
        reject("inGround", Tag::boolean(true));
        reject("HasBeenShot", Tag::byte(2));
        reject("LeftOwner", Tag::boolean(true));
        auto air = Tag::compound();
        air.set("Name", Tag::string("minecraft:air"));
        reject("inBlockState", std::move(air));
        auto bow = field(actor, "weapon");
        bow.set("id", Tag::string("minecraft:bow"));
        reject("weapon", std::move(bow));
        const auto target = dir.root / "refused";
        shot.pierced_players.push_back({33, 34});
        require(!anvil::export_world(state, bundle, target, output), "cannot restore pierced players");
        shot.pierced_players.clear();
        state.next_entity_id = 3;
        shot.pierced.push_back({2});
        require(!anvil::export_world(state, bundle, target, output), "cannot restore pierced entities");
        shot.pierced.clear();
        shot.pierce = 0;
        e.arrow().in_ground = true;
        require(!anvil::export_world(state, bundle, target, output), "a fresh direct impact requires its block");
        e.arrow().in_ground = false;
        e.tick_count = 1;
        shot.has_origin = false;
        require(!anvil::export_world(state, bundle, target, output) && !fs::exists(target),
                "a legacy shot still touching its owner cannot recover the launch flag");
    }
}
auto& spear(WorldDump& state, const Items& items) {
    auto& t = projectile(state, EntityKind::trident).trident();
    t.owner = {43, 56};
    t.pickup = 1;
    t.projectile = items.parse("trident[custom_data={label:\"actual\"},damage=1]");
    t.fire = items.bundle.protocol == 769 ? -1 : 0;
    t.launched = t.left_owner = true;
    t.yaw = -13.5f;
    t.pitch = 8.125f;
    return t;
}

CIRCUIT_TEST("Anvil tridents preserve the thrower, wear and impact but restart the short grounded timer") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        const auto& bundle = items.bundle;
        auto state = range();
        spear(state, items);
        auto& mob = spear(state, items);
        mob.owner = {};
        mob.mob_owner = {51, 77};
        mob.pickup = 0;
        mob.projectile = items.parse("trident[damage=41]");
        mob.dealt_damage = true;
        auto& stuck = spear(state, items);
        stuck.projectile = items.parse("trident[!damage,!max_damage,max_stack_size=5]");
        stuck.projectile.count = bundle.protocol == 769 ? 3 : 1;
        stuck.in_ground = true;
        stuck.life = 3;
        stuck.shake = 4;
        stuck.last_impact = blocks::stone();
        stuck.embedded_ticks = 3;
        auto& shot = *bolt(state, items).arrow().shot;
        shot.projectile = items.parse("arrow[custom_data={a:3},intangible_projectile={}]");
        shot.creative_only = true;
        fixture::Directory dir;
        const auto path = dir.root / "range";
        const auto out = anvil::export_world(state, bundle, path, output);
        require(out && out->entities == 4, out ? "three tridents and an arrow" : out.error());
        const auto root = saved(path);
        const auto& rows = field(root, "Entities").items();
        const auto& first = rows.at(0);
        require(field(first, "id") == Tag::string("minecraft:trident") &&
                field(first, "Fire") == Tag::short_(bundle.protocol == 769 ? -1 : 0) &&
                field(first, "HasBeenShot") == Tag::boolean(true) && !first.find("weapon") &&
                field(first, "SoundEvent") == Tag::string("minecraft:item.trident.hit_ground"), "player launch");
        require(field(rows.at(1), "pickup") == Tag::byte(0) && field(rows.at(1), "DealtDamage") == Tag::boolean(true) &&
                field(rows.at(1), "Owner") != field(first, "Owner"), "a mob retains the distinct launch owner");
        require(field(rows.at(2), "SoundEvent") == Tag::string("minecraft:entity.arrow.hit") &&
                field(rows.at(2), "life") == Tag::short_(3) && field(rows.at(2), "inGround") == Tag::boolean(true) &&
                field(field(rows.at(2), "inBlockState"), "Name") == Tag::string("minecraft:stone"), "recorded contact");
        for (auto index : {0, 3}) {
            const auto& entity = rows.at(index);
            const auto& custom = field(field(field(entity, "item"), "components"), "minecraft:custom_data");
            require(bundle.protocol == 772 ? field(entity, "data") == custom : !entity.find("data"),
                    "only 1.21.8 copies ammunition data into the entity");
        }
        const storage::Checkpoint cp{version, std::string(portal_rules), 0, state, {}};
        require(storage::decode_checkpoint(storage::encode_checkpoint(cp)) == cp, "native resume retains both clocks");
        state.level(DimensionId::overworld).entities.at(2).trident().embedded_ticks = 0;
        const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
        require(read && read->report.unsupported.empty() && read->state.overworld().entities == state.overworld().entities,
                read ? "an Anvil restart begins a fresh grounded interval" : read.error());
        const auto copy = dir.root / "copy";
        require(anvil::export_world(read->state, bundle, copy, output).has_value() && saved(copy) == root,
                "a cold restart leaves the complete entity records unchanged");
    }
}

CIRCUIT_TEST("Anvil tridents reject ambiguous owners, divergent custom data and unrepresentable return flight") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        const auto& bundle = items.bundle;
        auto state = range();
        auto& t = spear(state, items);
        fixture::Directory dir;
        const auto path = dir.root / "range";
        require(anvil::export_world(state, bundle, path, output).has_value(), "write a valid player throw");
        const auto root = saved(path);
        const auto& source = field(root, "Entities").items().at(0);
        const auto store = [&](Tag actor) {
            auto entries = Tag::list(TagType::compound);
            entries.push(std::move(actor));
            replace(path, root, std::move(entries));
        };
        auto changed = source;
        changed.set("data", Tag::compound());
        store(std::move(changed));
        require(!anvil::import_world(path, bundle, {.entity_namespace = realm}), "conflicting ammunition copies");
        changed = source;
        changed.set("DealtDamage", Tag::byte(2));
        store(std::move(changed));
        require(!anvil::import_world(path, bundle, {.entity_namespace = realm}), "noncanonical impact flag");
        changed = source;
        changed.set("pickup", Tag::byte(0));
        store(std::move(changed));
        require(!anvil::import_world(path, bundle, {.entity_namespace = realm, .reserved_players = {t.owner}}),
                "a known offline player cannot become a mob");
        auto unowned = Tag::compound();
        for (std::size_t i = 0; i < source.keys().size(); ++i)
            if (source.keys()[i] != "Owner") unowned.set(source.keys()[i], source.items()[i]);
        for (std::int8_t pickup : {0, 1, 2}) {
            unowned.set("pickup", Tag::byte(pickup));
            store(unowned);
            const auto cold = anvil::import_world(path, bundle, {.entity_namespace = realm});
            require(cold && cold->state.overworld().entities.size() == 1, cold ? "one unowned trident" : cold.error());
            const auto& loaded = cold->state.overworld().entities.front().trident();
            require(loaded.ownerless && loaded.pickup == pickup && loaded.owner == PlayerKey{} &&
                    loaded.mob_owner == circuit::entity::Uuid{}, "pickup does not invent a thrower");
            const auto again = dir.root / ("pickup" + std::to_string(pickup));
            auto expected = root;
            auto actors = Tag::list(TagType::compound);
            actors.push(unowned);
            expected.set("Entities", std::move(actors));
            require(anvil::export_world(cold->state, bundle, again, output).has_value() && saved(again) == expected,
                    "the absent owner and actual pickup byte round-trip");
        }
        unowned.set("pickup", Tag::byte(3));
        store(std::move(unowned));
        require(!anvil::import_world(path, bundle, {.entity_namespace = realm}), "a trident has only three pickup modes");
        const auto skip = anvil::import_world(path, bundle, {.unsupported = anvil::Unsupported::substitute, .entity_namespace = realm});
        require(skip && skip->report.unsupported.size() == 1 && skip->report.unsupported.begin()->second == 1 &&
                skip->state.overworld().entities.empty(), "explicit substitution reports the invalid pickup mode");
        const auto target = dir.root / "refused";
        t.pickup = 0;
        require(!anvil::export_world(state, bundle, target, output) && !fs::exists(target), "ambiguous player pickup");
        t.pickup = 1;
        t.returning = t.dealt_damage = true;
        require(!anvil::export_world(state, bundle, target, output) && !fs::exists(target),
                "Anvil has no active return flag");
    }
}

CIRCUIT_TEST("Anvil trident recovery retains the full carried enchantment registry and damaged stack") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        const auto& bundle = items.bundle;
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = circuit::server::load_server_data(bundle, {jar, {}}).value();
        const std::string levels = "{loyalty:3,channeling:1,impaling:5}";
        const auto text = "trident[damage=8,enchantments=" + (bundle.protocol == 769 ? "{levels:" + levels + "}" : levels) + "]";
        const auto weapon = circuit::server::item_argument(text, items.tables, items.codec, data.components);
        require(weapon && weapon->consumed == text.size(), text);
        auto state = range();
        auto& t = spear(state, items);
        t.projectile = weapon->stack;
        t.dealt_damage = true;
        t.last_impact = blocks::stone();
        t.in_ground = true;
        fixture::Directory dir;
        const auto path = dir.root / "range";
        const anvil::ExportOptions options{.components = data.components, .expected_entity_namespace = realm};
        const auto out = anvil::export_world(state, bundle, path, options);
        require(out && out->entities == 1, out ? "one trident" : out.error());
        const auto read = anvil::import_world(path, bundle, {.components = data.components, .entity_namespace = realm});
        require(read && read->state.overworld().entities == state.overworld().entities,
                read ? "cold load retains the stack before re-evaluating Loyalty" : read.error());
    }
}

CIRCUIT_TEST("Anvil keeps unowned tridents without inventing an owner and preserves the ordered Tags list") {
    using circuit::gameplay::EntityTags;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        const auto& bundle = items.bundle;
        auto state = range();
        auto& t = spear(state, items);
        t.owner = {};
        t.pickup = 0;
        t.ownerless = true;
        t.in_ground = t.dealt_damage = true;
        t.life = 7;
        t.last_impact = blocks::stone();
        t.projectile = items.parse("trident");
        t.tags = EntityTags::make({"z:last", "a first", std::string("a\0b", 3), "\xf0\x9f\x8c\x8d"}).value();
        state.level(DimensionId::overworld).entities.front().velocity = {};
        auto& fresh = spear(state, items);
        fresh.owner = {};
        fresh.pickup = 0;
        fresh.ownerless = true;
        fresh.launched = fresh.left_owner = false;
        auto& owned = spear(state, items);
        owned.tags = EntityTags::make({"one"}).value();
        fixture::Directory dir;
        const auto path = dir.root / "range";
        const auto written = anvil::export_world(state, bundle, path, output);
        require(written && written->entities == 3, written ? "three tridents" : written.error());
        const auto root = saved(path);
        const auto& all = field(root, "Entities").items();
        const auto& first = all.at(0);
        const auto& tags = field(first, "Tags").items();
        require(!first.find("Owner") && field(first, "pickup") == Tag::byte(0) && tags.size() == 4 &&
                tags.at(0) == Tag::string("z:last") && tags.at(1) == Tag::string("a first") &&
                !all.at(1).find("Owner") && !all.at(1).find("Tags") && all.at(2).find("Owner") &&
                all.at(2).find("Tags"), "optional owner and tags are independent");
        const auto loaded = anvil::import_world(path, bundle, {.entity_namespace = realm});
        require(loaded && loaded->state.overworld().entities == state.overworld().entities,
                loaded ? "all owner, tag, position and motion fields" : loaded.error());
        const auto copy = dir.root / "again";
        require(anvil::export_world(loaded->state, bundle, copy, output).has_value() && saved(copy) == root,
                "entity records are stable after a cold restart");
        const auto reject = [&](std::string key, Tag value) {
            auto bad = first;
            bad.set(std::move(key), std::move(value));
            auto entries = Tag::list(TagType::compound);
            entries.push(std::move(bad));
            replace(path, root, std::move(entries));
            require(!anvil::import_world(path, bundle, {.entity_namespace = realm}), "reject ambiguous tags or owner");
        };
        reject("Owner", Tag::int_array({0, 0, 0, 0}));
        reject("Owner", Tag::int_array({1, 2, 3}));
        reject("pickup", Tag::byte(-1));
        reject("Tags", Tag::list(TagType::end));
        reject("Tags", Tag::string("first"));
        auto duplicate = Tag::list(TagType::string);
        duplicate.push(Tag::string("same"));
        duplicate.push(Tag::string("same"));
        reject("Tags", std::move(duplicate));
    }
}

CIRCUIT_TEST("Anvil keeps unowned arrow histories, ordered tags and fresh rocket state without a thrower") {
    using circuit::gameplay::EntityTags;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        const auto& bundle = items.bundle;
        auto state = range();
        const auto labels = EntityTags::make({"z-last", "a first", "x:cmd"}).value();
        for (int duration : {-1, 0, 201, 2147483647}) {
            auto& e = projectile(state, EntityKind::arrow);
            auto& a = e.arrow();
            auto& shot = a.shot.emplace();
            shot.has_origin = shot.ownerless = true;
            shot.pickup_disabled = duration <= 0;
            shot.creative_only = duration == 201;
            shot.projectile = items.parse("spectral_arrow");
            a.spectral_duration = duration;
            if (!duration) {
                require(e.set_projectile_tags(labels), "tagged spectral arrow");
                shot.recorded_air = a.in_ground = true;
                a.life = 7;
            }
        }
        auto& arrow = projectile(state, EntityKind::arrow).arrow();
        auto& shot = arrow.shot.emplace();
        shot.has_origin = shot.ownerless = shot.launched = shot.left_owner = true;
        shot.projectile = items.parse("arrow[max_stack_size=1,max_damage=32,damage=7,custom_data={stamp:4}]");
        shot.weapon = items.parse("bow[damage=390]");
        auto& firework = rocket(state, items);
        auto& r = firework.rocket();
        r.owner = {};
        r.angled = r.left_owner = false;
        r.life = r.explosions = 0;
        r.projectile = items.parse("firework_rocket");
        require(firework.set_projectile_tags(labels), "tagged rocket");
        fixture::Directory dir;
        const auto path = dir.root / "range";
        const auto out = anvil::export_world(state, bundle, path, output);
        require(out && out->entities == 6, out ? "unowned records" : out.error());
        const auto root = saved(path);
        const auto& rows = field(root, "Entities").items();
        for (const auto& row : rows) require(!row.find("Owner"), "never manufacture a zero owner");
        for (std::size_t i = 0; i < 4; ++i) {
            require(field(rows.at(i), "Duration") == Tag::int_(state.overworld().entities.at(i).arrow().spectral_duration) &&
                    field(rows.at(i), "pickup") == Tag::byte(i < 2 ? 0 : i == 2 ? 2 : 1) &&
                    !rows.at(i).find("weapon"), "individual duration, pickup mode and absent weapon");
        }
        require(field(field(rows.at(1), "inBlockState"), "Name") == Tag::string("minecraft:air") &&
                !rows.at(0).find("inBlockState") && field(rows.at(1), "Tags") == field(rows.at(5), "Tags"),
                "explicit air and command labels survive independently of player action");
        require(!rows.at(4).find("data") &&
                field(field(field(rows.at(4), "weapon"), "components"), "minecraft:damage") == Tag::int_(390) &&
                field(field(field(rows.at(4), "item"), "components"), "minecraft:damage") == Tag::int_(7),
                "the archived bow retains raw damage and the recoverable projectile retains its own stack");
        require(field(rows.at(5), "Fire") == Tag::short_(0) &&
                field(rows.at(5), "HasBeenShot") == Tag::boolean(false), "fresh rocket before the first advance");
        const auto loaded = anvil::import_world(path, bundle, {.entity_namespace = realm});
        require(loaded && loaded->state.overworld().entities == state.overworld().entities,
                loaded ? "all unowned projectiles recovered" : loaded.error());
        const storage::Checkpoint cp{version, std::string(portal_rules), 0, loaded->state, {}};
        const auto again = dir.root / "copy";
        const auto restored = storage::decode_checkpoint(storage::encode_checkpoint(cp));
        require(restored == cp && anvil::export_world(restored->state, bundle, again, output) && saved(again) == root,
                "all official fields remain stable through a checkpoint");
    }
}

CIRCUIT_TEST("Anvil preserves ownerless throwable flight and refuses ambiguous owners and water state") {
    using circuit::gameplay::EntityTags;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        const auto& bundle = items.bundle;
        auto state = range();
        const auto tags = EntityTags::make({"throw", "cold"}).value();
        for (const auto& [kind, item] : {
                 std::pair{EntityKind::snowball, "snowball[custom_data={probe:1b}]"},
                 std::pair{EntityKind::egg, "egg[custom_data={probe:1b}]"},
                 std::pair{EntityKind::experience_bottle, "experience_bottle[custom_data={probe:1b}]"},
                 std::pair{EntityKind::ender_pearl, "ender_pearl[custom_data={probe:1b}]"}}) {
            for (bool launched : {false, true}) {
                auto& e = projectile(state, kind);
                auto& flight = (kind == EntityKind::snowball ? e.snowball().thrown :
                                kind == EntityKind::egg ? e.egg().thrown :
                                kind == EntityKind::experience_bottle ? e.experience_bottle().thrown :
                                e.ender_pearl().thrown).emplace();
                flight.ownerless = true;
                flight.launched = flight.left_owner = launched;
                flight.yaw = 7.25f;
                flight.pitch = -40.f;
                if (!launched) flight.projectile = items.parse(item);
                require(e.set_projectile_tags(tags), "tagged throw");
            }
        }
        fixture::Directory dir;
        const auto path = dir.root / "range";
        const auto out = anvil::export_world(state, bundle, path, output);
        require(out && out->entities == 8, out ? "eight throws" : out.error());
        const auto root = saved(path);
        const auto& rows = field(root, "Entities").items();
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const auto& row = rows.at(i);
            const bool launched = i % 2;
            const auto& item = field(row, "Item");
            require(!row.find("Owner") && !row.find("data") && field(row, "Tags").items().size() == 2 &&
                    field(item, "id") == field(row, "id") && field(item, "count") == Tag::int_(1),
                    "one item and ordered tags without an owner or duplicate item data");
            require(field(row, "HasBeenShot") == Tag::boolean(launched) && bool(row.find("LeftOwner")) == launched &&
                    field(row, "Fire") == Tag::short_(bundle.protocol == 769 && launched ? -1 : 0) &&
                    bool(item.find("components")) != launched, "initial and advanced records");
        }
        const auto loaded = anvil::import_world(path, bundle, {.entity_namespace = realm});
        require(loaded && loaded->state.overworld().entities == state.overworld().entities,
                loaded ? "all ownerless flight states recovered" : loaded.error());
        const storage::Checkpoint cp{version, std::string(portal_rules), 0, loaded->state, {}};
        const auto restored = storage::decode_checkpoint(storage::encode_checkpoint(cp));
        const auto again = dir.root / "again";
        require(restored == cp && anvil::export_world(restored->state, bundle, again, output) && saved(again) == root,
                "a new cold world retains every carried stack, launch bit and label");
        const auto reject = [&](Tag actor) {
            auto entries = Tag::list(TagType::compound);
            entries.push(std::move(actor));
            replace(path, root, std::move(entries));
            require(!anvil::import_world(path, bundle, {.entity_namespace = realm}), "invalid ownerless pearl");
        };
        const auto& pearl = rows.back();
        auto altered = pearl;
        altered.set("Owner", Tag::int_array({0, 0, 0, 0}));
        reject(altered);
        altered.set("Owner", Tag::int_array({1, 2, 3, 4}));
        reject(altered);
        altered = pearl;
        altered.set("HasBeenShot", Tag::byte(2));
        reject(altered);
        altered = pearl;
        altered.set("Item", field(rows.front(), "Item"));
        reject(altered);
        const auto refused = dir.root / "water";
        state.level(DimensionId::overworld).entities.back().ender_pearl().in_water = true;
        require(!anvil::export_world(state, bundle, refused, output) && !fs::exists(refused),
                "an unsupported previous water drag cannot be silently erased");
    }
}

CIRCUIT_TEST("Anvil distinguishes a dispenser copy from independent data on a plain arrow") {
    using circuit::gameplay::EntityTags;
    const Items items("java-1.21.8");
    const auto& bundle = items.bundle;
    auto state = range();
    auto& spectral = projectile(state, EntityKind::arrow).arrow();
    spectral.spectral_duration = 173;
    auto& shot = spectral.shot.emplace();
    shot.has_origin = shot.ownerless = shot.copies_data = true;
    shot.projectile = items.parse("spectral_arrow[custom_data={probe:1b}]");
    auto& plain = projectile(state, EntityKind::arrow);
    auto& faded = plain.arrow().shot.emplace();
    faded.has_origin = faded.ownerless = true;
    const auto components = items.parse("arrow[custom_data={probe:1b}]").components;
    require(plain.set_projectile_tags(EntityTags::make({"lone"}).value()) &&
            plain.set_arrow_data(components), "standalone actor compound");
    fixture::Directory dir;
    const auto path = dir.root / "original";
    const auto out = anvil::export_world(state, bundle, path, output);
    require(out && out->entities == 2, out ? "two data sources" : out.error());
    const auto root = saved(path);
    const auto& rows = field(root, "Entities").items();
    const auto& mirrored = field(rows.front(), "data");
    require(mirrored == field(field(field(rows.front(), "item"), "components"), "minecraft:custom_data") &&
            field(rows.front(), "Duration") == Tag::int_(173), "simultaneous stored duration and mirror");
    require(mirrored == field(rows.back(), "data") && !field(rows.back(), "item").find("components") &&
            field(field(rows.back(), "item"), "id") == Tag::string("minecraft:arrow"), "plain pickup with actor data");
    const auto loaded = anvil::import_world(path, bundle, {.entity_namespace = realm});
    require(loaded && loaded->state.overworld().entities == state.overworld().entities,
            loaded ? "both data sources reconstructed" : loaded.error());
    const storage::Checkpoint cp{"java-1.21.8", std::string(portal_rules), 0, loaded->state, {}};
    const auto restored = storage::decode_checkpoint(storage::encode_checkpoint(cp));
    const auto again = dir.root / "again";
    require(restored == cp && anvil::export_world(restored->state, bundle, again, output) && saved(again) == root,
            "no data migration between the entity and pickup stack");
    const auto reject = [&](Tag actor, Tag value) {
        actor.set("data", std::move(value));
        auto entries = Tag::list(TagType::compound);
        entries.push(std::move(actor));
        replace(path, root, std::move(entries));
        require(!anvil::import_world(path, bundle, {.entity_namespace = realm}), "reject a contradictory actor compound");
    };
    auto other = mirrored;
    other.set("probe", Tag::byte(2));
    reject(rows.front(), std::move(other));
    reject(rows.back(), Tag::compound());
    reject(rows.back(), Tag::int_(7));
    const Items older("java-1.21.4");
    require(!anvil::export_world(state, older.bundle, dir.root / "old", output), "release mismatch");
}

CIRCUIT_TEST("Anvil distinguishes the two splash entity identifiers from the common item identifier") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        const auto& bundle = items.bundle;
        auto state = range();
        for (bool launched : {false, true}) {
            auto& e = projectile(state, EntityKind::splash);
            auto& flight = e.splash().thrown.emplace();
            flight.ownerless = true;
            flight.launched = flight.left_owner = launched;
            flight.left_owner = true;
            flight.extinguished = launched && bundle.protocol == 769;
            flight.yaw = 12.5f;
            flight.pitch = -7.25f;
            flight.projectile = items.parse(launched ?
                "splash_potion[custom_data={probe:1b},potion_contents={potion:\"minecraft:harming\"}]" :
                "splash_potion");
            require(e.set_projectile_tags(circuit::gameplay::EntityTags::make({"probe", "cold"}).value()),
                    "tagged splash potion");
        }
        fixture::Directory dir;
        const auto path = dir.root / "potions";
        const auto out = anvil::export_world(state, bundle, path, output);
        require(out && out->entities == 2, out ? "two potions" : out.error());
        const auto root = saved(path);
        const auto& rows = field(root, "Entities").items();
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const auto& row = rows.at(i);
            const auto& item = field(row, "Item");
            require(!row.find("Owner") && !row.find("data") && field(row, "Tags").items().size() == 2 &&
                    field(row, "id") == Tag::string(bundle.protocol == 769 ? "minecraft:potion" : "minecraft:splash_potion") &&
                    field(item, "id") == Tag::string("minecraft:splash_potion") && field(item, "count") == Tag::int_(1) &&
                    field(row, "Fire") == Tag::short_(0) && bool(item.find("components")) == (i == 1),
                    "one copy of custom data and the original zero fire even when marked as launched");
        }
        const auto loaded = anvil::import_world(path, bundle, {.entity_namespace = realm});
        require(loaded && loaded->state.overworld().entities == state.overworld().entities,
                loaded ? "both splash potions recovered" : loaded.error());
        const storage::Checkpoint cp{version, std::string(portal_rules), 0, loaded->state, {}};
        const auto restored = storage::decode_checkpoint(storage::encode_checkpoint(cp));
        const auto again = dir.root / "again";
        require(restored == cp && anvil::export_world(restored->state, bundle, again, output) && saved(again) == root,
                "custom and unmodified splash potions survive a second cold load");
        const auto reject = [&](std::string key, Tag wrong) {
            auto actor = rows.back();
            actor.set(std::move(key), std::move(wrong));
            auto entries = Tag::list(TagType::compound);
            entries.push(std::move(actor));
            replace(path, root, std::move(entries));
            require(!anvil::import_world(path, bundle, {.entity_namespace = realm}), "unsupported splash potion record");
        };
        reject("id", Tag::string(bundle.protocol == 769 ? "minecraft:splash_potion" : "minecraft:potion"));
        reject("Owner", Tag::int_array({1, 2, 3, 4}));
        reject("Item", Tag::compound());
        reject("Fire", Tag::short_(3));
        if (bundle.protocol == 772) reject("Fire", Tag::short_(-1));
        const auto wet = dir.root / "wet";
        state.level(DimensionId::overworld).entities.back().splash().in_water = true;
        require(!anvil::export_world(state, bundle, wet, output) && !fs::exists(wet),
                "a previous water drag has no Anvil field");
    }
}

CIRCUIT_TEST("a lingering throw and its cloud keep the owner and only native storage keeps the contact guard") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        const auto& bundle = items.bundle;
        const auto& codec = *circuit::protocol::ComponentCodec::for_protocol(bundle.protocol);
        const auto flask = items.parse("lingering_potion[potion_contents={potion:swiftness,custom_color:1122867},"
                                       "custom_data={launch:1b}]");
        const auto dose = circuit::server::thrown_effects(codec, flask, true).value();
        require(dose.cloud_item != flask && dose.cloud_item.components.added().size() == 1, "store only the dose");
        const PlayerKey owner{338, 2};
        auto state = range();
        auto& ball = projectile(state, EntityKind::splash);
        ball.splash().lingering = true;
        auto& shot = ball.splash().thrown.emplace();
        shot.projectile = flask;
        shot.launched = shot.left_owner = true;
        shot.owner = owner;
        auto& body = projectile(state, EntityKind::area_effect_cloud);
        body.velocity = {};
        auto& cloud = body.area_cloud();
        cloud.age = 10;
        cloud.radius = 2.495f;
        auto& stored = cloud.potion.edit();
        stored.owner = owner;
        stored.potion = dose.cloud_item;
        stored.color = 0xff112233U;
        cloud.victims.push_back({owner.hi, owner.lo, 30, true});
        const storage::Checkpoint cp{version, std::string(portal_rules), 0, state, {}};
        const auto loaded = storage::decode_checkpoint(storage::encode_checkpoint(cp));
        require(loaded == cp && loaded->state.overworld().entities.at(1).area_cloud().victims == cloud.victims,
                "player flags and contact deadline are native");
        fixture::Directory dir;
        const auto path = dir.root / "world";
        const auto written = anvil::export_world(state, bundle, path, output);
        require(written && written->entities == 2, written ? "both entities" : written.error());
        const auto root = saved(path);
        const auto& list = field(root, "Entities").items();
        const bool old = bundle.protocol == 769;
        const auto& flight = list.at(0);
        const auto& area = list.at(1);
        require(field(flight, "id") == Tag::string(old ? "minecraft:potion" : "minecraft:lingering_potion") &&
                field(flight, "HasBeenShot") == Tag::boolean(true) &&
                field(flight, "Owner") == field(area, "Owner"), "launch class and attribution");
        require(field(area, "WaitTime") == Tag::int_(10) && field(area, "Duration") == Tag::int_(600) &&
                field(area, "RadiusPerTick") == Tag::float_(-.005f) && field(area, "RadiusOnUse") == Tag::float_(-.5f) &&
                field(field(area, "potion_contents"), "custom_color") == Tag::int_(1122867), "observed cloud fields");
        require(old ? !area.find("potion_duration_scale") &&
                      field(field(area, "Particle"), "color") == Tag::int_(-15654349) :
                      !area.find("Particle") && field(area, "potion_duration_scale") == Tag::float_(.25f),
                "release-specific particle and multiplier");
        const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
        cloud.victims.clear();
        require(read && read->report.unsupported.empty() && read->state.overworld().entities == state.overworld().entities,
                read ? "Anvil restores the dose without per-target timers" : read.error());
        const auto copy = dir.root / "copy";
        require(anvil::export_world(read->state, bundle, copy, output).has_value() && saved(copy) == root, "no drift");
        auto bad = area;
        bad.set("RadiusPerTick", Tag::float_(-.01f));
        auto altered = Tag::list(TagType::compound);
        altered.push(std::move(bad));
        replace(copy, root, std::move(altered));
        const auto malformed = anvil::import_world(copy, bundle, {.entity_namespace = realm});
        require(!malformed || !malformed->report.unsupported.empty(), "unsupported decay is never normalized");
    }
}
} // namespace
