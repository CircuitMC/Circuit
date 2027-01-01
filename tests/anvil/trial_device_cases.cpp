// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "saved_world.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/trial_cell.hpp>
#include <circuit/server/anvil.hpp>
#include "../../src/server/trial_data.hpp"

namespace {
using namespace circuit::test;
namespace fixture = circuit::test::column_fixture;
namespace anvil = circuit::server::anvil;
using fixture::Tag;
constexpr circuit::entity::Uuid space{72, 54};

Tag recorded_cage(const VersionBundle& bundle, int x, int z) {
    const auto column = fixture::read(saved_world::directory(bundle.schema.content_release), "region", static_cast<unsigned>(x / 16));
    const auto& boxes = column.find("block_entities")->items();
    const auto cage = std::ranges::find_if(boxes, [&](const Tag& tag) {
        return tag.find("x")->integer() == x && tag.find("y")->integer() == -60 && tag.find("z")->integer() == z;
    });
    require(cage != boxes.end(), "recorded cage");
    return *cage;
}

CIRCUIT_TEST("ordinary spawner light limits keep the recorded scalar and release-specific pair") {
    const auto block = registry_block("spawner");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto cage = recorded_cage(bundle, 5, 13);
        const auto& limits = *cage.find("SpawnData")->find("custom_spawn_rules");
        // Omit only the unsupported inventory slots. Use the original
        // limits for a strict import, without the substitution path.
        std::vector<std::string> lost;
        auto saved = circuit::server::without_spawn_gear(cage, lost).value();
        auto data = *saved.find("SpawnData");
        data.set("custom_spawn_rules", limits);
        saved.set("SpawnData", data);
        const auto read = anvil::read_block_data(bundle, {}, block, saved);
        require(read && read->plan && read->plan->current.light == cage_plan::LightRule{3, 3, 0, 7},
                "strict import of the recorded limits");
        const auto written = anvil::write_block_data(bundle, {}, block, *read);
        require(written && *written->find("SpawnData")->find("custom_spawn_rules") == limits,
                "both the values and their tag types survive export");
        // Build the previous Circuit format independently of the current
        // writer. Even a constant used to carry both endpoints.
        const auto range = [](int low, int high) {
            auto tag = Tag::compound();
            tag.set("min_inclusive", Tag::int_(low));
            tag.set("max_inclusive", Tag::int_(high));
            return tag;
        };
        auto old = Tag::compound();
        old.set("block_light_limit", range(3, 3));
        old.set("sky_light_limit", range(0, 7));
        data.set("custom_spawn_rules", std::move(old));
        saved.set("SpawnData", std::move(data));
        require(anvil::read_block_data(bundle, {}, block, saved) == read, "older Circuit compound limits still load");
        saved.set("Delay", Tag::int_(50));
        require(!anvil::read_block_data(bundle, {}, block, saved), "the clock still requires shorts");
    }
}

CIRCUIT_TEST("a fixed spawner candidate with custom data survives an empty alternatives list") {
    const auto block = registry_block("spawner");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        BlockEntity cage;
        cage.kind = BlockType::other;
        cage.spawner.emplace(SpawnerMob::zombie);
        cage_plan::Plan fixed;
        fixed.current.creature.id = "minecraft:zombie";
        fixed.current.creature.no_ai = true;
        cage.plan = cage_plan::Record(fixed);
        const auto written = anvil::write_block_data(bundle, {}, block, cage).value();
        const auto empty = recorded_cage(bundle, 5, 10);
        require(*written.find("SpawnPotentials") == *empty.find("SpawnPotentials"), "same empty list as on disk");
        require(anvil::read_block_data(bundle, {}, block, written) == cage, "keep the fixed choice and NoAI");
    }
}

CIRCUIT_TEST("a structure template round trips a configured spawner without the chunk packing flag") {
    const auto block = registry_block("spawner");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        BlockEntity cage;
        cage.kind = BlockType::other;
        cage.spawner.emplace(SpawnerMob::breeze);
        cage.spawner->delay = 37;
        auto tag = anvil::write_block_data(bundle, {}, block, cage).value();
        require(!tag.find("keepPacked") && !tag.find("x"), "template omits chunk fields");
        require(anvil::read_block_data(bundle, {}, block, tag) == cage, "species and delay survive placement");
        tag.set("keepPacked", Tag::byte(1));
        require(!anvil::read_block_data(bundle, {}, block, tag), "an explicit packed record stays unsupported");
    }
}

CIRCUIT_TEST("substitution keeps the trial when an inline ominous choice carries individual gear") {
    const auto block = registry_block("trial_spawner");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto cage = recorded_cage(bundle, 25, 13);
        std::vector<std::string> lost;
        auto copy = circuit::server::without_spawn_gear(cage, lost).value();
        const auto baseline = circuit::server::read_trial_cell(bundle, copy, block).value();
        auto expected = *baseline.trial.spawner();
        require(expected.players.size() == 1 && expected.spawned == 2 && expected.cooldown == 99 &&
                std::holds_alternative<std::string>(expected.ominous), "history and named profile retained");

        // Put the same recorded zombie in the other profile, leaving
        // only the gear in the ominous choice to be removed.
        copy.set("ominous_config", *cage.find("normal_config"));
        expected.ominous = expected.normal;
        require(!circuit::server::read_trial_cell(bundle, copy, block), "strict mode still refuses individual slots");
        lost.clear();
        const auto fixed = circuit::server::without_spawn_gear(copy, lost);
        require(fixed && lost.size() == (bundle.protocol == 769 ? 2u : 1u) &&
                std::ranges::all_of(lost, [](const auto& field) {
                    return field.starts_with("ominous_config.spawn_potentials[0].data.entity.") && field.ends_with(" of minecraft:zombie");
                }), "report only the individual gear fields");
        const auto kept = circuit::server::read_trial_cell(bundle, *fixed, block);
        require(kept && kept->trial == trial::Record(expected), "preserve the encounter and both profiles");
    }
}

CIRCUIT_TEST("trial Anvil state preserves visible histories and clears only the private replay guards") {
    constexpr BlockPos pos{7, 74, 3};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool vault : {false, true}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        WorldDump world;
        world.entity_namespace = space;
        world.next_entity_id = 1;
        auto& level = world.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {0, 0}});
        const auto block = registry_block(vault ? "vault" : "trial_spawner");
        level.blocks.emplace_back(pos, block.raw());
        level.next_block_entity_order = 1;
        auto& box = level.block_entities.emplace_back(pos, BlockEntity{}).second;
        box.kind = BlockType::other;
        trial::Vault v;
        v.key = {items::trial_key, 1};
        v.connected = {{2, 4}};
        v.rewarded = {{8, 6}};
        v.pending = {{items::arrow, 3}, {items::egg, 1}};
        v.display = v.pending.back();
        v.resumes = 202;
        v.total = 2;
        v.last_failure = 31;
        trial::Spawner s;
        s.players = {{9, 2}};
        s.mobs = {{4, 1}};
        s.selected.emplace().id = "minecraft:zombie";
        s.spawned = 1;
        s.next = 44;
        s.next_item = 55;
        s.items = {{{items::arrow, 1}, 2}};
        box.trial = vault ? trial::Record(v) : trial::Record(s);
        fixture::Directory dir;
        const auto path = dir.root / "trial";
        const auto saved = anvil::export_world(world, bundle, path, {.expected_entity_namespace = space});
        require(saved.has_value(), saved ? "saved chamber" : saved.error());
        const auto column = fixture::read(path);
        const auto& row = column.find("block_entities")->items().at(0);
        require(bool(row.find("components")) == (bundle.protocol == 772) &&
                bool(row.find("server_data")) == vault && bool(row.find("spawn_data")) != vault, "release and kind");
        auto invalid = row;
        invalid.set("extra", Tag::int_(1));
        require(!circuit::server::read_trial_cell(bundle, invalid, block), "unknown fields stay opaque");
        const auto restored = anvil::import_world(path, bundle, {.entity_namespace = space, .read_flat_biome = true});
        v.last_failure.reset();
        s.next_item = 0;
        s.items.clear();
        box.trial = vault ? trial::Record(v) : trial::Record(s);
        require(restored && restored->state.overworld().block_entities.at(0).second == box, "cold trial record");
    }
}

CIRCUIT_TEST("native interaction history, marker compounds and display-specific fields round trip") {
    for (auto version : {"java-1.21.4","java-1.21.8"})
        for (auto kind : {EntityKind::interaction,EntityKind::marker,EntityKind::block_display,
                          EntityKind::item_display,EntityKind::text_display}) {
            const auto& bundle = **BundleRegistry::select_for_replay(version,portal_rules);
            WorldDump world;
            world.entity_namespace = space;
            world.next_entity_id = 2;
            world.time = 81;
            auto& level = world.level(DimensionId::overworld);
            level.chunks.push_back({.pos = {0,0}});
            auto& e = level.entities.emplace_back(kind);
            e.assign_spawn_id({1});
            e.uuid = {8,2};
            e.position = {1.,72.,3.};
            e.velocity = {.1,.2,.3};
            auto& d = e.exhibit().object;
            e.exhibit().tags = EntityTags::make({"pivot"}).value();
            d.yaw = 20;
            d.pitch = 30;
            if (kind == EntityKind::interaction) {
                d.attack = {{9,12},11};
                d.use = {{8,13},23};
                d.flags = Exhibit::response;
                d.width = 2.25f;
                d.height = 1.75f;
            } else if (kind >= EntityKind::item_display) {
                auto& v = d.transform;
                v.translation = {1.f,2.f,-3.f};
                v.right = {1.f,0.f,0.f,0.f};
                v.start = 3;
                v.sky = 11;
                v.light = 12;
                if (kind == EntityKind::block_display) d.state = blocks::stone().raw();
                if (kind == EntityKind::item_display) d.item = {items::egg,5};
            }
            if (kind == EntityKind::marker || kind == EntityKind::text_display) {
                using circuit::protocol::nbt::Tag;
                auto tag = Tag::compound();
                if (kind == EntityKind::marker) tag.set("n",Tag::byte(23));
                else {
                    tag = Tag::string(bundle.protocol == 769 ? "\"sun\"" : "sun");
                    d.text_protocol = bundle.protocol;
                    d.caption.flags = 19;
                }
                circuit::protocol::Writer buffer;
                circuit::protocol::nbt::write_network(buffer,tag);
                d.attachment = StorageLiteral::read(buffer.bytes()).value();
            }
            fixture::Directory dir;
            const auto path = dir.root / "exhibit";
            require(anvil::export_world(world,bundle,path,{.expected_entity_namespace = space}).has_value(),"native save");
            const auto read = anvil::import_world(path,bundle,{.entity_namespace = space});
            require(read && read->report.unsupported.empty() && read->state.overworld().entities.size() == 1,"native load");
            d.transform.start = 0;
            const auto& back = read->state.overworld().entities.front();
            require(back.kind == kind && back.position == e.position && back.velocity == e.velocity &&
                    back.exhibit() == e.exhibit(),"native data without transient interpolation trigger");
        }
}

CIRCUIT_TEST("native hanging records preserve the face and anchor and follow each empty-frame codec") {
    for (auto version : {"java-1.21.4","java-1.21.8"}) for (int mode = 0; mode <= 3; ++mode) {
        const auto& bundle = **BundleRegistry::select_for_replay(version,portal_rules);
        WorldDump world;
        world.entity_namespace = space;
        world.next_entity_id = 2;
        world.time = 81;
        auto& level = world.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {0,0}});
        const auto kind = mode == 3 ? EntityKind::painting : mode == 2 ? EntityKind::glow_item_frame : EntityKind::item_frame;
        auto& e = level.entities.emplace_back(kind);
        e.assign_spawn_id({1});
        e.uuid = {8,2};
        auto& p = e.wall();
        p.tags = EntityTags::make({"panel"}).value();
        p.support_ticks = 85;
        auto& d = p.object;
        d.cell = {4,66,7};
        d.face = mode == 0 ? Direction::up : mode == 1 ? Direction::down : Direction::west;
        if (mode == 3) d.variant = painting_index("minecraft:skull_and_roses",bundle.protocol).value();
        else {
            d.fixed = d.invisible = true;
            d.rotation = 5;
            d.chance = .25f;
            if (mode) d.item = {items::egg,1};
        }
        e.position = d.center(mode == 3);
        fixture::Directory dir;
        const auto path = dir.root / "wall";
        const auto saved = anvil::export_world(world,bundle,path,{.expected_entity_namespace = space});
        require(saved.has_value(),"write hanging object");
        const auto read = anvil::import_world(path,bundle,{.entity_namespace = space});
        require(read && read->report.unsupported.empty() && read->state.overworld().entities.size() == 1,"load hanging object");
        p.support_ticks = 0;
        if (!mode && bundle.protocol == 769) {
            d.rotation = 0;
            d.chance = 1.f;
        }
        const auto& back = read->state.overworld().entities.front();
        require(back.kind == kind && back.position == e.position && back.wall() == p,"native attachment data");
    }
}

CIRCUIT_TEST("native fang records preserve Warmup and Owner without exporting animation progress") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        WorldDump world;
        world.entity_namespace = space;
        world.next_entity_id = 2;
        world.time = 81;
        auto& level = world.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {0, 0}});
        auto& e = level.entities.emplace_back(EntityKind::evoker_fangs);
        e.assign_spawn_id({1});
        e.uuid = {8, 2};
        e.position = {4.5, 70.5, 3.5};
        e.velocity = {.25, .2, 0.};
        e.last_tick = 81;
        e.tick_count = 19;
        auto& o = e.fangs();
        o.warmup = -8;
        o.active = 8;
        o.owner = {19, 11};
        o.tags = EntityTags::make({"plus"}).value();
        o.yaw = 45;
        o.pitch = 8;
        o.silent = o.no_gravity = o.glowing = true;
        fixture::Directory dir;
        const auto path = dir.root / "fangs";
        const auto saved = anvil::export_world(world, bundle, path, {.expected_entity_namespace = space});
        require(saved && saved->entities == 1 && std::ranges::any_of(saved->notes, [](const auto& line) {
            return line.find("evoker fangs") != std::string::npos;
        }), "report the elapsed timer reset");
        const auto read = anvil::import_world(path, bundle, {.entity_namespace = space});
        require(read && read->report.unsupported.empty() && read->state.overworld().entities.size() == 1, "read evoker fangs");
        o.active = 0;
        const auto& after = read->state.overworld().entities.front();
        require(after.kind == e.kind && after.position == e.position && after.velocity == e.velocity &&
                after.fangs() == o && !after.tick_count, "warmup, owner and tags");
    }
}

CIRCUIT_TEST("Anvil stores the original ominous delay, stack and rotation, without private elapsed age") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        WorldDump world;
        world.entity_namespace = space;
        world.next_entity_id = 2;
        world.time = 81;
        auto& level = world.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {0, 0}});
        auto& e = level.entities.emplace_back(EntityKind::ominous_item_spawner);
        e.assign_spawn_id({1});
        e.uuid = {8, 2};
        e.position = {4.5, 70.5, 3.5};
        e.velocity = {.25, .2, 0.};
        e.last_tick = 81;
        e.tick_count = 19;
        auto& o = e.ominous_item();
        o.after = 34;
        o.tags = EntityTags::make({"plus"}).value();
        o.item = {items::egg, 3};
        o.yaw = 45;
        o.pitch = 8;
        o.silent = o.no_gravity = o.glowing = true;
        fixture::Directory dir;
        const auto path = dir.root / "ominous";
        const auto saved = anvil::export_world(world, bundle, path, {.expected_entity_namespace = space});
        require(saved && saved->entities == 1 && std::ranges::any_of(saved->notes, [](const auto& line) {
            return line.find("ominous item spawners") != std::string::npos;
        }), "report the elapsed timer reset");
        const auto read = anvil::import_world(path, bundle, {.entity_namespace = space});
        require(read && read->report.unsupported.empty() && read->state.overworld().entities.size() == 1, "read item source");
        const auto& after = read->state.overworld().entities.front();
        require(after.kind == e.kind && after.position == e.position && after.velocity == e.velocity &&
                after.ominous_item() == o && !after.tick_count, "public delay and full stack");
    }
}
} // namespace
