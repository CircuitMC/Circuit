// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "format_records.hpp"
#include <circuit/gameplay/trial_cell.hpp>
#include <circuit/storage/world_directory.hpp>

namespace {
using namespace circuit::contracts;
using namespace circuit::gameplay;
using namespace circuit::storage::detail;
using circuit::test::require;
namespace storage = circuit::storage;

CIRCUIT_TEST("trial and vault columns keep their independent choices, clocks and player order") {
    constexpr BlockPos at{-4, 67, 8};
    constexpr PlayerKey first{UINT64_MAX - 1, 0}, second{1, UINT64_MAX};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto dimension : level_order) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto state = [&](std::string_view name) {
            const auto id = registry::find_block(bundle.schema.content_release, name).value();
            return BlockState::registered(registry::block(id).default_state);
        };
        const ChunkKey key{dimension, chunk_of(at)};
        storage::Checkpoint image{game, std::string(portal_rules), 14, {}, {}};
        image.state.entity_namespace = circuit::entity::Uuid{14, 99};
        image.state.next_entity_id = 1;
        auto& level = image.state.level(dimension);
        level.chunks.push_back({key.pos, 1, ChunkLevel::unloaded, 34, 34});
        const auto old = encode_column(level, 55);
        require(decode_column(old, key, 55) == level, "unchanged empty column");
        level.blocks.emplace_back(at, state("trial_spawner").raw());
        level.next_block_entity_order = 1;
        auto& box = level.block_entities.emplace_back(at, BlockEntity{}).second;
        box.kind = BlockType::other;
        trial::Spawner s;
        s.normal = "minecraft:trial_chamber/melee/zombie/normal";
        s.players = {second, first};
        s.mobs = {{4, 7}, {0x8000000000000031ULL, 33}};
        s.selected = trial::Spawn{.id = "minecraft:zombie", .position = Vec3{-3.75, 66.5, 7.125}, .equipment = {}, .baby = true};
        s.reward = "minecraft:spawners/trial_chamber/key";
        s.spawned = 7;
        s.next = 109;
        s.ends = 202;
        s.next_item = 123;
        s.items = {{{items::arrow, 1}, 3}, {{items::fire_charge, 1}, 17}};
        box.trial = trial::Record(s);
        const auto roundtrip = [&](std::byte marker) {
            require(box.valid_trial() && level.valid_bound_inventories(false, false), "matching cell");
            auto bytes = encode_column(level, 55);
            require(bytes.at(11) == marker && decode_column(bytes, key, 55) == circuit::test::column_payload(level), "trial column marker");
            bytes.at(11) = std::byte{189};
            require(!decode_column(bytes, key, 55), "wrong marker cannot silently discard trial fields");
            require(storage::decode_checkpoint(storage::encode_checkpoint(image)) == image, "exact chamber save");
        };
        roundtrip(std::byte{190});
        level.blocks[0].second = state("vault").raw();
        require(!level.valid_bound_inventories(false, false), "spawner record on a vault");
        trial::Vault vault;
        vault.key = {items::trial_key, 1};
        vault.rewarded = {first, second};
        vault.connected = {{6, 8}};
        vault.display = {items::arrow, 8};
        vault.pending = {{items::snowball, 3}, vault.display};
        vault.total = 3;
        vault.resumes = 400;
        vault.last_failure = 0;
        box.trial = trial::Record(vault);
        roundtrip(std::byte{191});
        box.slots.emplace_back();
        require(!box.valid_trial(), "vault cannot double as an inventory");
        level.block_entities.clear();
        level.blocks.clear();
        level.next_block_entity_order = 0;
        require(encode_column(level, 55) == old, "markers leave no footprint in empty columns");
    }
}

CIRCUIT_TEST("a raid keeps separate dimension ids, the original omen cell and active wave health") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        storage::Checkpoint c{game, std::string(portal_rules), 41, {}, {}};
        c.state.entity_namespace = circuit::entity::Uuid{18, 42};
        c.state.next_entity_id = 1;
        c.state.time = 200;
        const auto before = c.state;
        auto& s = c.state.raids;
        s.marks.push_back({{1,UINT64_MAX}, {-16,63,0}, DimensionId::overworld});
        for (auto& l : s.levels) {
            l.clock = 2457;
            auto& r = l.events.emplace_back();
            r.id = l.last_id = 2;
            r.omen = 3;
            r.center = {4,-60,1};
            r.groups = 5;
            r.waves = 5;
            r.started = true;
            r.cooldown = 0;
            r.ticks = 1657;
            r.total = 414.f;
            r.heroes.push_back({4,UINT64_MAX});
            r.members.push_back({{UINT64_MAX,1}, 2.5f, 5});
        }
        require(s.valid() && digest(c.state) != digest(before), "membership participates in the world digest");
        const auto bytes = storage::encode_checkpoint(c);
        require(storage::decode_checkpoint(bytes) == c, "restore a wave and pending bad omen");
        auto& raid = s.levels[0].events[0];
        raid.members.push_back(raid.members.front());
        require(!s.valid(), "cannot count a raider twice");
        raid.members.pop_back();
        raid.groups = 7;
        require(!s.valid(), "normal difficulty has at most six waves");
        raid.groups = 5;
        raid.cooldown = 301;
        require(!s.valid(), "impossible countdown rejected");
    }
}

CIRCUIT_TEST("a spawner keeps its candidates under marker 297 and in replay tag 305") {
    namespace cage_plan = circuit::contracts::cage_plan;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        storage::Checkpoint c{game, std::string(portal_rules), 41, {}, {}};
        c.state.entity_namespace = circuit::entity::Uuid{14, 55};
        c.state.next_entity_id = 1;
        auto& level = c.state.level(DimensionId::overworld);
        const BlockPos pos{1, 1, 1};
        level.chunks.push_back({{}, 1, ChunkLevel::unloaded, 0, 0});
        const auto id = registry::find_block(BundleRegistry::select_for_replay(game, portal_rules).value()->schema.content_release, "spawner").value();
        const auto host = BlockState::registered(registry::block(id).default_state).raw();
        level.blocks.emplace_back(pos, host);
        level.next_block_entity_order = 1;
        BlockEntity box{};
        box.kind = BlockType::other;
        box.spawner = PassiveSpawner{AnimalSpecies::cow};
        level.block_entities = {{pos, box}};
        const auto plain = storage::encode_checkpoint(c);
        const auto digest_before = circuit::gameplay::digest(c.state);
        cage_plan::Plan plan;
        plan.current.creature.id = "minecraft:cow";
        plan.current.light = cage_plan::LightRule{0, 7, 0, 15};
        cage_plan::Candidate zombie;
        zombie.creature.id = "minecraft:zombie";
        zombie.creature.baby = zombie.creature.no_ai = true;
        plan.potentials = {{plan.current, 1}, {zombie, 3}};
        auto& cell = level.block_entities.front().second;
        cell.plan = cage_plan::Record(plan);
        const auto bytes = storage::encode_checkpoint(c);
        require(bytes != plain && storage::decode_checkpoint(bytes) == c && circuit::gameplay::digest(c.state) != digest_before,
                "exact candidates");
        auto column = encode_column(level, 55);
        require(decode_column(column, {DimensionId::overworld, {}}, 55) == circuit::test::column_payload(level), "in a column");

        const SetBlock set{pos, host, {}, true, cell.spawner, {}, {}, {}, {}, {}, cell.plan};
        const TickInput input{1, {{1, set}}};
        const auto record = encode_tick_input(input);
        require(decode_tick_input(record) == input, "replay record");
        for (std::size_t n = 0; n < record.size(); ++n) require(!decode_tick_input(std::span(record).first(n)), "truncated record");
        require(supports_extensions(input.commands, portal_rules) && !supports_extensions(input.commands, player_rules), "v15 only");

        const auto refused = [&](cage_plan::Plan bad) {
            cell.plan = cage_plan::Record(std::move(bad));
            CommandQueue queue;
            auto body = set;
            body.plan = cell.plan;
            const bool admitted = cell.plan->valid() && bool(queue.admit(body));
            return !cell.valid_spawner() && (!admitted || cell.plan->valid());
        };
        auto bad = plan;
        bad.current.creature.id = "minecraft:pig";
        require(refused(bad), "the target is that of the current candidate");
        bad = plan;
        bad.potentials[0].weight = 0;
        require(refused(bad), "weightless candidate");
        bad = plan;
        bad.potentials[1].data.light = cage_plan::LightRule{8, 7, 0, 15};
        require(refused(bad), "empty light range");
        bad = plan;
        bad.potentials.resize(circuit::contracts::trial::max_choices + 1, bad.potentials[0]);
        require(refused(bad), "too many candidates");
        bad = plan;
        bad.potentials[0].data.creature.size = 2;
        require(refused(bad), "a cow has no size");
        cell.plan = {};
        require(storage::encode_checkpoint(c) == plain, "a plain spawner keeps the earlier bytes");
    }
}

CIRCUIT_TEST("a siege keeps its spot and the attempts to come under marker 299") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        storage::Checkpoint c{game, std::string(portal_rules), 41, {}, {}};
        c.state.entity_namespace = circuit::entity::Uuid{14, 55};
        c.state.next_entity_id = 1;
        c.state.spawn_monsters = true;
        const auto plain = storage::encode_checkpoint(c);
        const auto before = c;
        using circuit::gameplay::SiegeState;
        using enum SiegeState::Stage;
        for (const SiegeState& s : {SiegeState{{-30, 64, 12}, 20, 0, begun}, SiegeState{{5, 70, -31}, 1, 2, begun},
                                    SiegeState{.stage = decided}, SiegeState{.stage = begun}}) {
            c.state.siege = s;
            require(!first_difference(before.state, c.state).empty(), "world comparison sees a siege");
            const auto bytes = storage::encode_checkpoint(c);
            require(bytes != plain && storage::decode_checkpoint(bytes) == c, "exact siege");
        }
        const auto refused = [&](SiegeState s, bool monsters) {
            c.state.siege = s;
            c.state.spawn_monsters = monsters;
            try { (void)storage::encode_checkpoint(c); }
            catch (const std::invalid_argument&) { return true; }
            return false;
        };
        require(refused({{0, 64, 0}, 21, 0, begun}, true) && refused({{0, 64, 0}, 3, 3, begun}, true) &&
                refused({{0, 64, 0}, 3, 0, decided}, true) && refused({{0, 64, 0}, 0, 0, begun}, true) &&
                refused({.stage = begun}, false), "out of range or without monsters");
        c.state.siege = {};
        c.state.spawn_monsters = true;
        require(storage::encode_checkpoint(c) == plain, "a day without a siege keeps the earlier bytes");
    }
}

CIRCUIT_TEST("the sky of the last tick is stored under marker 316 where the time does not tell it") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        storage::Checkpoint c{game, std::string(portal_rules), 41, {}, {}};
        c.state.entity_namespace = circuit::entity::Uuid{14, 55};
        c.state.next_entity_id = 1;
        const auto plain = storage::encode_checkpoint(c);
        const auto before = c;
        for (const std::uint8_t dark : {0, 4, 11}) {
            c.state.darkness = dark;
            require(!first_difference(before.state, c.state).empty() && digest(before.state) != digest(c.state), "a comparison sees it");
            const auto bytes = storage::encode_checkpoint(c);
            require(bytes != plain && storage::decode_checkpoint(bytes) == c, "exact darkness");
        }
        const auto refused = [&] {
            try { (void)storage::encode_checkpoint(c); }
            catch (const std::invalid_argument&) { return true; }
            return false;
        };
        c.state.darkness = 12;
        require(refused(), "out of range");
        c.state.darkness.reset();
        require(storage::encode_checkpoint(c) == plain, "a usual sky keeps the earlier bytes");
    }
}

CIRCUIT_TEST("a locked difficulty is stored under marker 326") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        storage::Checkpoint c{game, std::string(portal_rules), 41, {}, {}};
        c.state.entity_namespace = circuit::entity::Uuid{14, 55};
        c.state.next_entity_id = 1;
        c.state.difficulty = 2;
        const auto plain = storage::encode_checkpoint(c);
        const auto before = c;
        c.state.difficulty_locked = true;
        require(!first_difference(before.state, c.state).empty() && digest(before.state) != digest(c.state), "a comparison sees it");
        for (const bool rules : {false, true}) {
            c.state.host_rules.pvp = !rules;
            const auto bytes = storage::encode_checkpoint(c);
            require(bytes != plain && storage::decode_checkpoint(bytes) == c, "the lock alone and beside other markers");
        }
        c.state.host_rules = {};
        c.state.difficulty_locked = false;
        require(storage::encode_checkpoint(c) == plain, "an open difficulty keeps the earlier bytes");
    }
}

CIRCUIT_TEST("the insomnia delay is a world clock and must belong to an enabled monster pass") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        storage::Checkpoint c{game, std::string(portal_rules), 41, {}, {}};
        c.state.entity_namespace = circuit::entity::Uuid{14, 55};
        c.state.next_entity_id = 1;
        c.state.spawn_monsters = true;
        c.state.time = 99;
        const auto before = c;
        for (auto ticks : {1, 1200, 2380}) {
            c.state.insomnia_delay = ticks;
            require(!first_difference(before.state, c.state).empty(), "world comparison sees a changed timer");
            require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "exact insomnia countdown");
        }
        for (auto ticks : {2381, 1}) {
            c.state.insomnia_delay = ticks;
            c.state.spawn_monsters = ticks > 1;
            bool rejected{};
            try { (void)storage::encode_checkpoint(c); }
            catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "reject an excessive or orphan countdown");
        }
    }
}

CIRCUIT_TEST("wandering trader schedule round-trips between minutes independently of monster clocks") {
    for (auto game : {"java-1.21.4","java-1.21.8"}) {
        storage::Checkpoint c{game,std::string(portal_rules),41,{},{}};
        c.state.entity_namespace = circuit::entity::Uuid{13,22};
        c.state.next_entity_id = 1;
        c.state.time = 25012;
        const auto original = c;
        auto& cycle = c.state.traders;
        cycle.delay = 0;
        cycle.chance = 50;
        cycle.interval = 188;
        cycle.last = {12,92};
        require(!first_difference(c.state,original.state).empty() && digest(c.state) != digest(original.state),
                "the spawn clock and its latest visitor contribute to canonical state");
        require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,"save the fraction of the minute");
        for (auto interval : {0,1201}) {
            cycle.interval = interval;
            bool failed{};
            try { (void)storage::encode_checkpoint(c); }
            catch (const std::invalid_argument&) { failed = true; }
            require(failed,"reject an impossible trader clock");
        }
    }
}

CIRCUIT_TEST("the patrol delay is a world clock and must belong to an enabled monster pass") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        storage::Checkpoint c{game, std::string(portal_rules), 41, {}, {}};
        c.state.entity_namespace = circuit::entity::Uuid{14, 55};
        c.state.next_entity_id = 1;
        c.state.spawn_monsters = true;
        c.state.time = 99;
        const auto before = c;
        for (auto ticks : {1, 12000, 13199}) {
            c.state.patrol_delay = ticks;
            require(!first_difference(before.state, c.state).empty(), "world comparison sees a changed timer");
            require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "exact patrol countdown");
        }
        for (auto ticks : {13200, 1}) {
            c.state.patrol_delay = ticks;
            c.state.spawn_monsters = ticks > 1;
            bool rejected{};
            try { (void)storage::encode_checkpoint(c); }
            catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "reject an excessive or orphan countdown");
        }
    }
}

CIRCUIT_TEST("vehicle loot marker 288 protects sealed carts") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) for (auto dim : level_order) {
        storage::Checkpoint c{game, std::string(portal_rules), 41, {}, {}};
        c.state.entity_namespace = circuit::entity::Uuid{14, 55};
        c.state.time = 99;
        c.state.next_entity_id = 2;
        auto& level = c.state.level(dim);
        const ChunkKey key{dim, {-1, 0}};
        level.chunks.push_back({key.pos, 1, ChunkLevel::unloaded, 34, 34});
        auto& actor = level.entities.emplace_back(EntityKind::minecart);
        actor.assign_spawn_id({1});
        actor.uuid = {8, 1};
        CartData cargo{.type=CartType::chest};
        cargo.slots.resize(27);
        cargo.loot = {DeferredLoot::Table::named,-965003786091945441LL,"minecraft:chests/abandoned_mineshaft"};
        actor.minecart().load = CartRecord(cargo);
        actor.position = {-.5,64.,.5};
        actor.last_tick = 89;
        auto bytes = encode_column(level,55);
        require(bytes.at(10) == std::byte{1} && bytes.at(11) == std::byte{32} &&
                decode_column(bytes,key,55) == circuit::test::column_payload(level),"vehicle table, seed and unopened inventory");
        bytes.at(11) = std::byte{31};
        require(!decode_column(bytes,key,55),"wrong vehicle loot marker");
        require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,"sealed cart checkpoint");
        cargo.slots[5]={1,1};
        require(!cargo.valid(),"no mixed cargo");
        cargo.slots[5]={};
        // A vehicle without a stored seed, or with an explicit zero, rolls from
        // the table's sequence when it is first opened. Both are saved states.
        cargo.loot.seed=0;
        require(cargo.valid(),"unspecified seed");
        actor.minecart().load = CartRecord(cargo);
        require(decode_column(encode_column(level,55),key,55)==circuit::test::column_payload(level) &&
                storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,"unspecified seed survives");
        cargo.loot = {};
        cargo.loot.seed=1;
        require(!cargo.valid(),"no seed without a table");
    }
}

CIRCUIT_TEST("eye marker 287 keeps the destination and return decision") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) for (auto dim : level_order) {
        storage::Checkpoint c{game, std::string(portal_rules), 41, {}, {}};
        c.state.entity_namespace = circuit::entity::Uuid{14, 55};
        c.state.time = 99;
        c.state.next_entity_id = 2;
        auto& level = c.state.level(dim);
        const ChunkKey key{dim, {-1, 0}};
        level.chunks.push_back({key.pos, 1, ChunkLevel::unloaded, 34, 34});
        auto& actor = level.entities.emplace_back(EntityKind::eye_of_ender);
        actor.assign_spawn_id({1});
        actor.uuid = {8, 1};
        auto& data = actor.eye();
        data.tags = EntityTags::make({"protected","gallery"}).value();
        data.guided = true;
        data.survives = true;
        data.aim = {-11.25,72.,4.};
        actor.tick_count = 62;
        actor.velocity = {-.1,.35,.025};
        actor.position = {-.5,64.,.5};
        actor.last_tick = 89;
        auto bytes = encode_column(level,55);
        require(bytes.at(10) == std::byte{1} && bytes.at(11) == std::byte{31} &&
                decode_column(bytes,key,55) == circuit::test::column_payload(level),"flight state");
        bytes.at(11) = std::byte{30};
        require(!decode_column(bytes,key,55),"wrong actor marker");
        require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,"exact restore");
        data.guided = false;
        require(entity_payload_fault(actor).has_value(),"unguided eye with target");
    }
}

CIRCUIT_TEST("exhibit marker 283 preserves text layout and interpolation state") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) for (auto dim : level_order) {
        storage::Checkpoint c{game, std::string(portal_rules), 41, {}, {}};
        c.state.entity_namespace = circuit::entity::Uuid{14, 55};
        c.state.time = 99;
        c.state.next_entity_id = 2;
        auto& level = c.state.level(dim);
        const ChunkKey key{dim, {-1, 0}};
        level.chunks.push_back({key.pos, 1, ChunkLevel::unloaded, 34, 34});
        auto& actor = level.entities.emplace_back(EntityKind::text_display);
        actor.assign_spawn_id({1});
        actor.uuid = {8, 1};
        auto& data = actor.exhibit();
        data.tags = EntityTags::make({"protected","gallery"}).value();
        auto& d = data.object;
        d.caption.opacity = 71;
        d.caption.flags = 17;
        d.transform.start = -8;
        d.transform.duration = 31;
        d.transform.scale = {2.f,.5f,-1.f};
        actor.position = {-.5,64.,.5};
        actor.last_tick = 89;
        auto bytes = encode_column(level,55);
        require(bytes.at(10) == std::byte{1} && bytes.at(11) == std::byte{27} &&
                decode_column(bytes,key,55) == circuit::test::column_payload(level),"entity payload and trigger");
        bytes.at(11) = std::byte{26};
        require(!decode_column(bytes,key,55),"wrong actor marker");
        require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,"exact restore");
        d.caption.flags = 24;
        require(entity_payload_fault(actor).has_value(),"mutually exclusive alignment bits");
    }
}

CIRCUIT_TEST("wall marker 282 preserves frame contents and the next support check") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) for (auto dim : level_order) {
        storage::Checkpoint c{game, std::string(portal_rules), 41, {}, {}};
        c.state.entity_namespace = circuit::entity::Uuid{14, 55};
        c.state.time = 99;
        c.state.next_entity_id = 2;
        auto& level = c.state.level(dim);
        const ChunkKey key{dim, {-1, 0}};
        level.chunks.push_back({key.pos, 1, ChunkLevel::unloaded, 34, 34});
        auto& actor = level.entities.emplace_back(EntityKind::glow_item_frame);
        actor.assign_spawn_id({1});
        actor.uuid = {8, 1};
        auto& data = actor.wall();
        data.tags = EntityTags::make({"protected","gallery"}).value();
        data.support_ticks = 100;
        data.fire = -1;
        auto& d = data.object;
        d.cell = {-1,64,0};
        d.face = Direction::east;
        d.item = {items::arrow,1};
        d.rotation = 7;
        d.chance = .25f;
        d.invisible = d.glowing = true;
        actor.position = d.center(false);
        actor.tick_count = 89;
        actor.last_tick = 89;
        auto bytes = encode_column(level,55);
        require(bytes.at(10) == std::byte{1} && bytes.at(11) == std::byte{26} &&
                decode_column(bytes,key,55) == circuit::test::column_payload(level),"stack, attachment and clock");
        bytes.at(11) = std::byte{25};
        require(!decode_column(bytes,key,55),"wrong actor marker");
        require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c,"exact restore");
        data.support_ticks = 101;
        require(entity_payload_fault(actor).has_value(),"attachment check cannot be overdue");
    }
}

CIRCUIT_TEST("fang marker 245 preserves progress separately from signed Warmup") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) for (auto dim : level_order) {
        storage::Checkpoint c{game, std::string(portal_rules), 41, {}, {}};
        c.state.entity_namespace = circuit::entity::Uuid{14, 55};
        c.state.time = 99;
        c.state.next_entity_id = 2;
        auto& level = c.state.level(dim);
        const ChunkKey key{dim, {-1, 0}};
        level.chunks.push_back({key.pos, 1, ChunkLevel::unloaded, 34, 34});
        auto& actor = level.entities.emplace_back(EntityKind::evoker_fangs);
        actor.assign_spawn_id({1});
        actor.uuid = {8, 1};
        actor.position = {-.25, 64, .5};
        actor.velocity = {.25, .2, 0.};
        actor.tick_count = 32;
        actor.last_tick = 89;
        auto& data = actor.fangs();
        data.tags = EntityTags::make({"frozen", "trial"}).value();
        data.yaw = 45;
        data.pitch = -8;
        data.silent = data.no_gravity = data.glowing = data.invulnerable = true;
        data.fire = -1;
        data.owner = {8, 2};
        data.active = 9;
        data.warmup = -10;
        auto bytes = encode_column(level, 55);
        require(bytes.at(11) == std::byte{245} && decode_column(bytes, key, 55) == circuit::test::column_payload(level),
                "owner, warmup, live animation and tags");
        bytes.at(11) = std::byte{198};
        require(!decode_column(bytes, key, 55), "wrong actor marker");
        require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "exact restore");
        data.active = 23;
        require(entity_payload_fault(actor).has_value(), "expired fangs cannot be checkpointed");
    }
}

CIRCUIT_TEST("ominous item marker 198 preserves elapsed age separately from a signed public delay") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) for (auto dim : level_order) {
        storage::Checkpoint c{game, std::string(portal_rules), 41, {}, {}};
        c.state.entity_namespace = circuit::entity::Uuid{14, 55};
        c.state.time = 99;
        c.state.next_entity_id = 2;
        auto& level = c.state.level(dim);
        const ChunkKey key{dim, {-1, 0}};
        level.chunks.push_back({key.pos, 1, ChunkLevel::unloaded, 34, 34});
        auto& actor = level.entities.emplace_back(EntityKind::ominous_item_spawner);
        actor.assign_spawn_id({1});
        actor.uuid = {8, 1};
        actor.position = {-.25, 64, .5};
        actor.velocity = {.25, .2, 0.};
        actor.tick_count = 32;
        actor.last_tick = 89;
        auto& data = actor.ominous_item();
        data.tags = EntityTags::make({"frozen", "trial"}).value();
        data.yaw = 45;
        data.pitch = -8;
        data.silent = data.no_gravity = data.glowing = data.invulnerable = true;
        data.fire = -1;
        for (auto delay : {INT64_MIN, std::int64_t{83}, INT64_MAX}) {
            data.after = delay;
            data.item = delay < 0 ? ItemStack{} : ItemStack{items::arrow, 3};
            auto bytes = encode_column(level, 55);
            require(bytes.at(11) == std::byte{198} && decode_column(bytes, key, 55) == circuit::test::column_payload(level),
                    "age, delay, tags, stack and independent motion");
            bytes.at(11) = std::byte{195};
            require(!decode_column(bytes, key, 55), "no actor without its marker");
            require(storage::decode_checkpoint(storage::encode_checkpoint(c)) == c, "exact ominous save");
        }
    }
}
} // namespace
