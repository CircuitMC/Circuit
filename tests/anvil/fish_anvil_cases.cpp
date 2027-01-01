// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "nested_fixture.hpp"
#include "../../src/server/anvil_fish.hpp"
#include <circuit/server/anvil.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>

namespace {
using namespace circuit::test;
namespace anvil = circuit::server::anvil;
namespace storage = circuit::storage;
namespace fixture = circuit::test::column_fixture;
namespace fs = std::filesystem;
using fixture::Tag;
using fixture::TagType;
using nested_fixture::Items;
using nested_fixture::origin;

constexpr circuit::entity::Uuid fish_space{321, 412};
const anvil::ExportOptions fish_output{.expected_entity_namespace = fish_space};

WorldDump pool() {
    WorldDump state;
    state.entity_namespace = fish_space;
    state.next_entity_id = 1;
    state.time = 39;
    state.level(DimensionId::overworld).chunks.push_back({.pos = {0, 0}});
    return state;
}

Entity& fish_in(WorldDump& state, EntityKind kind) {
    auto& actor = state.level(DimensionId::overworld).entities.emplace_back(kind);
    actor.assign_spawn_id({state.next_entity_id++});
    actor.uuid = {65, actor.id.value + 91};
    actor.last_tick = state.time;
    actor.position = {6.5, -53, 2.5};
    return actor;
}

CIRCUIT_TEST("Anvil restores four fish species, independent names and command bucket components through native recovery") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items data(version);
        const auto& bundle = data.bundle;
        const bool modern = bundle.protocol == 772;
        auto state = pool();
        auto name = Tag::compound();
        name.set("color", Tag::string("green"));
        name.set("italic", Tag::boolean(true));
        name.set("text", Tag::string("Bubble"));
        circuit::protocol::Writer encoded;
        circuit::protocol::nbt::write_network(encoded, name);
        const auto label = ComponentPatch::make(bundle.protocol, {{5, encoded.take()}}, {}, {});
        for (const auto kind : {EntityKind::cod, EntityKind::salmon, EntityKind::tropical_fish, EntityKind::pufferfish}) {
            auto& actor = fish_in(state, kind);
            actor.air = 215;
            actor.velocity = {0.015625, -.125, 0};
            actor.fall_distance = 1.5;
            auto& f = actor.fish();
            f.health = 1.75f;
            f.fire = modern ? 0 : -1;
            f.no_ai = f.no_gravity = f.silent = f.invulnerable = f.glowing = true;
            f.persistent = f.left_handed = f.from_bucket = true;
            f.yaw = f.head_yaw = -80.f;
            f.pitch = 37.5f;
            f.tags = circuit::gameplay::EntityTags::make({"caught", "a second tag"}).value();
            f.speed_attribute = kind != EntityKind::tropical_fish;
            if (kind == EntityKind::salmon || kind == EntityKind::tropical_fish) {
                f.follow_bonus = .0625;
                f.zero_chances = !modern;
            }
            if (kind == EntityKind::salmon) f.variant = 2;
            if (kind == EntityKind::tropical_fish) f.variant = modern ? 117506305 : -1;
            if (kind == EntityKind::pufferfish) f.puff = 2;
            require(actor.set_animal_name(label, true), "set name without changing persistence");
        }
        auto& plain = fish_in(state, EntityKind::cod);
        plain.fish().follow_bonus = -.042;
        plain.fish().restored_hurt = 5;
        const auto salmon = data.parse(modern ? "salmon_bucket[salmon/size=small]" :
                                               "salmon_bucket[bucket_entity_data={type:small}]");
        const auto tropical = data.parse(modern ?
            "tropical_fish_bucket[tropical_fish/pattern=stripey,tropical_fish/base_color=orange,tropical_fish/pattern_color=gray]" :
            "tropical_fish_bucket[bucket_entity_data={BucketVariantTag:117506305}]");
        const auto named = data.parse("cod_bucket[bucket_entity_data={Health:2.5f,NoGravity:1b}]");
        const auto removed = data.parse("pufferfish_bucket[!bucket_entity_data]");
        std::vector<ItemStack> stacks{salmon, tropical, named, removed};
        stacks.resize(27);
        auto& level = state.level(DimensionId::overworld);
        level.blocks.emplace_back(origin, blocks::chest(Direction::north).raw());
        level.block_entities.emplace_back(origin, BlockEntity{.kind = BlockType::chest, .slots = stacks});
        fixture::Directory dir;
        const auto path = dir.root / "pool";
        const auto result = anvil::export_world(state, bundle, path, fish_output);
        require(result && result->entities == 5, result ? "five fish" : result.error());
        const auto read = anvil::import_world(path, bundle, {.entity_namespace = fish_space});
        require(read && read->report.unsupported.empty(), read ? "no skipped content" : read.error());
        require(read->state.overworld().entities == state.overworld().entities, "all traits and identities");
        require(block_entity_at(read->state, origin) && block_entity_at(read->state, origin)->slots == stacks,
                "real chest with added and removed components");
        const storage::Checkpoint cp{version, std::string(portal_rules), 0, read->state, {}};
        const auto copy = storage::decode_checkpoint(storage::encode_checkpoint(cp));
        require(copy && *copy == cp, "native resume after region import");
        const auto second = dir.root / "again";
        const auto saved = anvil::export_world(copy->state, bundle, second, fish_output);
        require(saved && saved->entities == 5, saved ? "re-export" : saved.error());
        const auto reopened = anvil::import_world(second, bundle, {.entity_namespace = fish_space});
        require(reopened && reopened->state.overworld().entities == state.overworld().entities &&
                block_entity_at(reopened->state, origin) && block_entity_at(reopened->state, origin)->slots == stacks,
                "second cold import");
    }
}

CIRCUIT_TEST("fish attacker identity and credit survive two cold loads without crediting a corpse") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const bool modern = bundle.protocol == 772;
        auto state = pool();
        for (bool dead : {false, true}) {
            auto& actor = fish_in(state, dead ? EntityKind::salmon : EntityKind::cod);
            auto& f = actor.fish();
            f.health = dead ? 0.f : 2.f;
            (dead ? f.hurt_time : f.restored_hurt) = 10;
            circuit::gameplay::AnimalAttacker source;
            if (modern) {
                source.owner = {0x40f5d98ba47921eeULL, 0xb1f71f0e20df21d4ULL};
                source.player = source.mob = true;
                if (!dead) f.player_credit = circuit::gameplay::player_credit_ticks;
            } else source.mob_stamp = 41;
            require(actor.set_animal_attacker(source), "loaded source");
        }
        fixture::Directory dir;
        for (int round : {0, 1}) {
            const auto path = dir.root / std::to_string(round);
            const auto saved = anvil::export_world(state, bundle, path, fish_output);
            require(saved && saved->entities == 2, saved ? "two actors" : saved.error());
            const auto read = anvil::import_world(path, bundle, {.entity_namespace = fish_space});
            require(read && read->state.overworld().entities == state.overworld().entities,
                    read ? "names and clocks" : read.error());
            const storage::Checkpoint checkpoint{version, std::string(portal_rules), 0, read->state, {}};
            const auto copy = storage::decode_checkpoint(storage::encode_checkpoint(checkpoint));
            require(copy == checkpoint, "native recovery of living and dead attacker records");
            state = copy->state;
            require(!state.overworld().entities.back().fish().player_credit, "no duplicate experience");
        }
    }
}

CIRCUIT_TEST("Anvil reload keeps fish motion while resetting local navigation and idle time") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        auto state = pool();
        auto& leader = fish_in(state, EntityKind::salmon);
        leader.fish().activity.school_delay = 188;
        leader.fish().variant = 1;
        const auto id = leader.id;
        auto& follower = fish_in(state, EntityKind::salmon);
        follower.position.x += 4.;
        follower.velocity = {-.0625, .013, 0.};
        auto& f = follower.fish();
        f.variant = 2;
        f.yaw = f.head_yaw = 90.f;
        f.speed_attribute = true;
        f.follow_bonus = -.065;
        f.activity.leader = id;
        f.activity.goal = circuit::gameplay::FishGoal::follow;
        f.activity.target = {6, -53, 2};
        f.activity.waypoint = {9, -53, 2};
        f.activity.speed = .125f;
        f.activity.path_ticks = 15;
        f.activity.repath_ticks = 3;
        f.idle_ticks = 550;
        fish_in(state, EntityKind::cod).fish().idle_ticks = 601;
        fish_in(state, EntityKind::tropical_fish).fish().variant = 117506305;
        const storage::Checkpoint cp{version, std::string(portal_rules), 0, state, {}};
        const auto restored = storage::decode_checkpoint(storage::encode_checkpoint(cp));
        require(restored && *restored == cp, "native restart keeps every field");

        fixture::Directory dir;
        const auto path = dir.root / "school";
        const auto saved = anvil::export_world(state, bundle, path, fish_output);
        require(saved && saved->entities == 4, saved ? "all fish saved" : saved.error());
        require(std::ranges::count(saved->notes,
                "Anvil resets navigation and idle time on load for 3 fish") == 1,
                "the report counts each affected fish exactly once");
        require(state == cp.state, "export does not alter the live world");
        const auto copy = anvil::import_world(path, bundle, {.entity_namespace = fish_space});
        require(copy && copy->report.unsupported.empty(), copy ? "no substitutions" : copy.error());
        auto expected = state.overworld().entities;
        for (auto& e : expected) {
            e.fish().activity = {};
            e.fish().idle_ticks = 0;
        }
        require(copy->state.overworld().entities == expected,
                "the same projection as an unload, retaining UUID, velocity and species data");
        const auto repeat = anvil::export_world(copy->state, bundle, dir.root / "again", fish_output);
        require(repeat && std::ranges::none_of(repeat->notes, [](const auto& note) {
            return note.contains("Anvil resets navigation");
        }), "no warning after the cold reset");
    }
}

CIRCUIT_TEST("Anvil refuses partial fish and live-only timers before writing a region") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        auto state = pool();
        auto& actor = fish_in(state, EntityKind::pufferfish);
        auto& f = actor.fish();
        f.puff = 1;
        fixture::Directory dir;
        const auto path = dir.root / "pool";
        const auto refuse = [&] {
            const auto result = anvil::export_world(state, bundle, path, fish_output);
            require(!result && !fs::exists(path), "no partial output");
        };
        f.inflate_ticks = 1;
        refuse();
        f.inflate_ticks = 0;
        f.head_yaw = 43.f;
        refuse();
        f.head_yaw = 0;
        f.idle_ticks = 602;
        refuse();
        f.idle_ticks = 0;
        f.activity.goal = circuit::gameplay::FishGoal::follow;
        f.activity.path_ticks = 7;
        refuse();
        f.activity = {};
        const auto saved = anvil::export_world(state, bundle, path, fish_output);
        require(saved && saved->entities == 1, saved ? "pufferfish" : saved.error());
        fixture::Directory scratch;
        fs::create_directory(scratch.root / "region");
        const auto mca = path / "entities/r.0.0.mca";
        const auto tmp = scratch.root / "region/r.0.0.mca";
        fs::copy_file(mca, tmp);
        auto column = fixture::read(scratch.root);
        const auto original = column.find("Entities")->items().at(0);
        require(*original.find("PuffState") == Tag::int_(1) && *original.find("FromBucket") == Tag::byte(0),
                "puff level and origin keep distinct types");
        const auto bad = [&](std::string field, Tag value) {
            auto record = original;
            record.set(std::move(field), std::move(value));
            record.set("UUID", Tag::int_array({0, 0, 0, 102}));
            auto actors = Tag::list(TagType::compound);
            actors.push(std::move(record));
            actors.push(original);
            column.set("Entities", std::move(actors));
            fixture::write(scratch.root, column);
            fs::copy_file(tmp, mca, fs::copy_options::overwrite_existing);
            const auto strict = anvil::import_world(path, bundle, {.entity_namespace = fish_space});
            require(!strict && strict.error().contains("minecraft:pufferfish"), "reject the unsupported record");
            const auto loose = anvil::import_world(path, bundle, {.unsupported = anvil::Unsupported::substitute,
                                                                 .entity_namespace = fish_space});
            require(loose && fixture::names_only(*loose, "minecraft:pufferfish", state.overworld().entities),
                    "only the good neighbor is assigned a local identity");
        };
        bad("PuffState", Tag::int_(3));
        bad("PuffState", Tag::byte(1));
        bad("Health", Tag::double_(2.5));
        bad("HurtByTimestamp", Tag::short_(1));
        bad("last_hurt_by_player", Tag::int_array({0, 0, 0, 321}));
        bad("last_hurt_by_mob", Tag::int_array({0, 0, 0, 321}));
        bad("ticks_since_last_hurt_by_mob", Tag::int_(4));
        bad("Tags", Tag::list(TagType::string));
        auto duplicate = Tag::list(TagType::string);
        duplicate.push(Tag::string("same"));
        duplicate.push(Tag::string("same"));
        bad("Tags", std::move(duplicate));
        bad("attributes", Tag::int_array({}));
        auto speed = Tag::compound();
        speed.set("id", Tag::string("minecraft:movement_speed"));
        speed.set("base", Tag::double_(.875));
        auto attributes = Tag::list(TagType::compound);
        attributes.push(std::move(speed));
        // A changed base is kept.
        auto fast = original;
        fast.set("attributes", attributes);
        auto actors = Tag::list(TagType::compound);
        actors.push(std::move(fast));
        column.set("Entities", std::move(actors));
        fixture::write(scratch.root, column);
        fs::copy_file(tmp, mca, fs::copy_options::overwrite_existing);
        const auto read = anvil::import_world(path, bundle, {.entity_namespace = fish_space});
        require(read.has_value(), read ? "" : read.error());
        const auto copy = scratch.root / "copy";
        require(anvil::export_world(read->state, bundle, copy, fish_output).has_value(), "write the faster fish");
        fs::copy_file(copy / "entities/r.0.0.mca", tmp, fs::copy_options::overwrite_existing);
        require(*fixture::read(scratch.root).find("Entities")->items().at(0).find("attributes") == attributes, "the base is unchanged");
        if (bundle.protocol == 769) {
            auto chances = Tag::list(TagType::float_);
            chances.push(Tag::float_(.085f));
            chances.push(Tag::float_(0));
            bad("HandDropChances", std::move(chances));
        }
        bad("Fire", Tag::short_(bundle.protocol == 769 ? -2 : -1));
    }
}

CIRCUIT_TEST("Anvil resolves an owned snowball only against a snow golem in the same dimension") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        const auto& bundle = items.bundle;
        auto state = pool();
        auto& first = fish_in(state, EntityKind::snowball);
        first.snowball().thrown = SnowballThrow{{}, -10.f, 13.f, true, {}, false, true};
        first.velocity = {.25, -.125, .5};
        first.seeded = true; // as every launched projectile
        first.own_random = LevelRandom(static_cast<std::int64_t>(first.id.value)).state();
        const auto unrelated = fish_in(state, EntityKind::witch).uuid;
        auto& golem = fish_in(state, EntityKind::snow_golem);
        auto& a = golem.mob().edit_equipped();
        std::get<SnowGolemData>(a.profile.data).pumpkin = false;
        a.profile.attributes = {GearAttribute::speed};
        auto& actors = state.level(DimensionId::overworld).entities;
        actors.front().snowball().caster = golem.uuid;
        fixture::Directory root;
        const auto dir = root.root / "snowman";
        const auto out = anvil::export_world(state, bundle, dir, fish_output);
        require(out && out->entities == 3, out ? "owned projectile" : out.error());
        const auto restored = anvil::import_world(dir, bundle, {.entity_namespace = fish_space});
        require(restored && restored->report.unsupported.empty() && restored->state.overworld().entities.size() == 3,
                restored ? "loaded all three actors" : restored.error());
        const auto& loaded = restored->state.overworld().entities;
        require(loaded.front().snowball() == actors.front().snowball() &&
                loaded.back().mob().equipped().profile == a.profile, "owner appears after projectile");
        const storage::Checkpoint cp{version, std::string(portal_rules), 0, restored->state, {}};
        require(storage::decode_checkpoint(storage::encode_checkpoint(cp)) == cp, "mixed owner layouts");
        actors.front().snowball().caster = unrelated;
        require(!anvil::export_world(state, bundle, root.root / "wrong", fish_output),
                "a witch UUID cannot verify ownership of a snowball");
    }
}

CIRCUIT_TEST("Anvil matches witch throwers after reading the whole dimension and preserves an owned kitten") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(version);
        const auto& bundle = items.bundle;
        auto state = pool();
        // The projectile precedes its caster in both the native and
        // exported lists. UUID, not region row order, links them.
        auto& first = fish_in(state, EntityKind::splash);
        first.splash().thrown = SnowballThrow{{}, -10.f, 13.f, true,
            items.parse("splash_potion[potion_contents=poison]"), false, true};
        first.velocity = {.25, -.125, .5};
        first.seeded = true; // as every launched projectile
        first.own_random = LevelRandom(static_cast<std::int64_t>(first.id.value)).state();
        auto& cat = fish_in(state, EntityKind::cat);
        cat.mob().follow_bonus = .015625;
        cat.mob().no_ai = true;
        auto& c = cat.mob().edit_cat();
        c.profile.owner = PlayerKey{1, 55};
        c.profile.collar = 3;
        c.profile.age = -22375;
        c.profile.forced_age = 1560;
        c.profile.variant = CatVariant::siamese;
        c.sitting_pose = c.profile.sitting = true;
        c.speed_attribute = true;
        c.cooled = bundle.protocol == 769;
        auto& witch = fish_in(state, EntityKind::witch);
        witch.mob().follow_bonus = -.03125;
        witch.mob().persistent = true;
        auto& w = witch.mob().edit_witch();
        w.can_join_raid = w.speed_attribute = true;
        w.restored_hurt = 2;
        w.cooled = bundle.protocol == 769;
        auto& actors = state.level(DimensionId::overworld).entities;
        actors.front().splash().set_mob_owner(witch.uuid);
        fixture::Directory root;
        const auto dir = root.root / "residents";
        const auto out = anvil::export_world(state, bundle, dir, fish_output);
        require(out && out->entities == 3, out ? "resident group" : out.error());
        const auto restored = anvil::import_world(dir, bundle, {.entity_namespace = fish_space});
        require(restored && restored->state.overworld().entities == actors,
                restored ? "courtship cause, raid eligibility and projectile owner" : restored.error());
        const storage::Checkpoint cp{version, std::string(portal_rules), 0, restored->state, {}};
        require(storage::decode_checkpoint(storage::encode_checkpoint(cp)) == cp, "mixed layouts");
        actors.front().splash().set_mob_owner(actors[1].uuid);
        require(!anvil::export_world(state, bundle, root.root / "wrong-source", fish_output),
                "a cat cannot stand in for a caster");
        actors.front().splash().set_mob_owner({37, 94});
        require(!anvil::export_world(state, bundle, root.root / "absent", fish_output),
                "cannot infer a nonplayer owner from a bare UUID");
        actors.front().splash().set_mob_owner(witch.uuid);
        w.drink = WitchDrink::healing;
        w.remaining = 17;
        require(!anvil::export_world(state, bundle, root.root / "drinking", fish_output),
                "a nonempty hand needs an independently recoverable drinking clock");
    }
}

CIRCUIT_TEST("Anvil keeps the last turn of a breeze memory and both observed attribute orders") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        auto state = pool();
        for (bool reverse : {false, true}) {
            auto& actor = fish_in(state, EntityKind::breeze);
            auto& m = actor.mob();
            m.follow_bonus = .03125;
            m.health = 21.f;
            auto& b = m.edit_breeze();
            b.landing = BlockPos{2, -60, 7};
            b.inhaling = reverse ? 1 : 9;
            b.shoot = 46;
            b.speed_attribute = true;
            b.reversed_attributes = reverse;
            b.cooled = bundle.protocol == 769;
            b.restored_hurt = 3;
        }
        fixture::Directory root;
        const auto dir = root.root / "breezes";
        const auto out = anvil::export_world(state, bundle, dir, fish_output);
        require(out && out->entities == 2, out ? "two memories" : out.error());
        const auto read = anvil::import_world(dir, bundle, {.entity_namespace = fish_space});
        require(read && read->state.overworld().entities == state.overworld().entities,
                read ? "finite memory and native order" : read.error());
    }
}

CIRCUIT_TEST("blaze and ghast Anvil keeps the birth, activation and visible injury fields") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        auto state = pool();
        for (const auto kind : {EntityKind::blaze, EntityKind::ghast}) for (const bool active : {false, true}) {
            auto& actor = fish_in(state, kind);
            auto& m = actor.mob();
            const bool blaze = kind == EntityKind::blaze;
            if (blaze) m.follow_bonus = .03125;
            if (!blaze) m.edit_airborne().power = active ? 0 : 3;
            if (!active) continue;
            m.no_ai = m.no_gravity = m.persistent = true;
            m.health = blaze ? 14.f : 7.5f;
            auto& flight = m.edit_airborne();
            flight.cooled = bundle.protocol == 769;
            flight.speed_attribute = true;
            flight.restored_hurt = 5;
            actor.velocity = {.0625, 0., -.125};
            actor.fall_distance = 1.25;
        }
        fixture::Directory root;
        for (unsigned pass = 0; pass != 2; ++pass) {
            const auto dir = root.root / std::to_string(pass);
            const auto result = anvil::export_world(state, bundle, dir, fish_output);
            require(result && result->entities == 4, result ? "all fliers" : result.error());
            const auto read = anvil::import_world(dir, bundle, {.entity_namespace = fish_space});
            require(read && read->state.overworld().entities == state.overworld().entities,
                    read ? "no re-rolled follow bonus or replacement movement attribute" : read.error());
            const storage::Checkpoint cp{version, std::string(portal_rules), 0, read->state, {}};
            const auto copy = storage::decode_checkpoint(storage::encode_checkpoint(cp));
            require(copy == cp, "the optional attribute and display clock cross the native boundary");
            state = copy->state;
        }
        auto& ghost = state.level(DimensionId::overworld).entities.back();
        auto& m = ghost.mob();
        m.no_ai = false;
        m.edit_airborne().charge = 19;
        m.head_yaw = 38.f;
        m.edit_airborne().restored_hurt = 0;
        m.hurt_time = 6;
        m.activity.last_hit = 4.f;
        const auto dir = root.root / "flight";
        const auto result = anvil::export_world(state, bundle, dir, fish_output);
        require(result && !result->notes.empty(), result ? "cold behavior disclosed" : result.error());
        const auto read = anvil::import_world(dir, bundle, {.entity_namespace = fish_space});
        require(read && read->state.overworld().entities.size() == 4, "cold reload keeps the ghast");
        const auto& cold = read->state.overworld().entities.back().mob();
        require(!cold.airborne().power && !cold.airborne().charge && cold.head_yaw == cold.yaw &&
                cold.airborne().restored_hurt == 6 && !cold.hurt_time && !cold.activity.last_hit,
                "no resumed projectile or inherited protection window");
    }
}

CIRCUIT_TEST("enderman Anvil preserves carried blocks, wound clocks and anger across two cold imports") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        auto state = pool();
        for (bool dead : {false, true}) {
            auto& actor = fish_in(state, EntityKind::enderman);
            auto& m = actor.mob();
            m.no_ai = m.no_gravity = true;
            m.enderman.carried = blocks::stone();
            m.anger_time = 347;
            if (!dead) m.angry_at = {0x100000002, 0x300000004};
            m.health = dead ? 0.f : 32.f;
            (dead ? m.hurt_time : m.enderman.restored_hurt) = 10;
            circuit::gameplay::AnimalAttacker source;
            if (bundle.protocol == 772) {
                source.owner = {0x40f5d98ba47921eeULL, 0xb1f71f0e20df21d4ULL};
                source.player = source.mob = source.loading = true;
                source.previous_stamp = 3;
                if (!dead) m.player_credit = circuit::gameplay::player_credit_ticks;
            } else source.mob_stamp = 3;
            require(actor.set_animal_attacker(source), "live or dead source");
        }
        fixture::Directory dir;
        for (int pass = 0; pass < 2; ++pass) {
            const auto path = dir.root / std::to_string(pass);
            const auto saved = anvil::export_world(state, bundle, path, fish_output);
            require(saved && saved->entities == 2, saved ? "two actors" : saved.error());
            const auto read = anvil::import_world(path, bundle, {.entity_namespace = fish_space});
            require(read && read->state.overworld().entities == state.overworld().entities,
                    read ? "enderman identity, cargo and injury" : read.error());
            const storage::Checkpoint cp{version, std::string(portal_rules), 0, read->state, {}};
            const auto copy = storage::decode_checkpoint(storage::encode_checkpoint(cp));
            require(copy == cp && !copy->state.overworld().entities.back().mob().player_credit,
                    "a corpse retains its attacker without duplicate experience");
            state = copy->state;
        }
    }
}


CIRCUIT_TEST("Anvil keeps a fish in the minecart that carries it") {
    for (auto version : {"java-1.21.4", "java-1.21.8"})
        for (const auto kind : {EntityKind::cod, EntityKind::salmon, EntityKind::tropical_fish, EntityKind::pufferfish}) {
            const Items data(version);
            auto state = pool();
            const auto fish = fish_in(state, kind).uuid;
            auto& cart = state.level(DimensionId::overworld).entities.emplace_back(EntityKind::minecart);
            cart.assign_spawn_id({state.next_entity_id++});
            cart.uuid = {66, 4};
            cart.last_tick = state.time;
            cart.position = {6.5, -53, 2.5};
            cart.vehicle_ride().edit().seats[0].creature = {1};
            const storage::Checkpoint c{version, std::string(portal_rules), 0, state, {}};
            require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "a state the server itself saves");
            fixture::Directory dir;
            const auto target = dir.root / "cart";
            const auto written = anvil::export_world(state, data.bundle, target, fish_output);
            require(written && written->entities == 2, written ? "two bodies" : written.error());
            const auto read = anvil::import_world(target, data.bundle, {.entity_namespace = fish_space});
            require(read.has_value(), read ? "" : read.error());
            const auto& back = read->state.overworld().entities;
            const auto hull = std::ranges::find(back, EntityKind::minecart, &Entity::kind);
            require(back.size() == 2 && hull != back.end(), "both are back");
            const auto rider = std::ranges::find(back, hull->vehicle_ride().read().seats[0].creature, &Entity::id);
            require(rider != back.end() && rider->uuid == fish && rider->kind == kind, "the fish still rides");
        }
}
} // namespace
