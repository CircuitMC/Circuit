// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/server/anvil.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <cstdlib>
#include <filesystem>

namespace {
using namespace circuit::test;
using circuit::gameplay::BiomeField;
using circuit::gameplay::ColumnBiomes;
namespace anvil = circuit::server::anvil;
namespace storage = circuit::storage;
namespace fs = std::filesystem;

constexpr circuit::entity::Uuid world_id{4, 2026};
constexpr auto nether = DimensionId::the_nether;
constexpr auto end = DimensionId::the_end;
constexpr auto primary = DimensionId::overworld;
constexpr BlockPos origin{-8, 63, 34};
constexpr auto column = chunk_of(origin);

struct Directory {
    fs::path root;
    Directory() {
        auto name = (fs::temp_directory_path() / "circuit-levels-XXXXXX").string();
        require(::mkdtemp(name.data()) != nullptr, "make dimension test directory");
        root = name;
    }
    ~Directory() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

WorldDump dimensions() {
    WorldDump state;
    state.time = 851;
    state.next_entity_id = 1;
    state.entity_namespace = world_id;
    for (const auto dim : {primary, nether, end}) {
        auto& l = state.level(dim);
        const auto i = static_cast<unsigned>(dim);
        BiomeField::Cells cells(ColumnBiomes::cell_count(dim));
        for (std::size_t j = 0; j < cells.size(); ++j) cells[j] = (j + j / 16 + i) % 3;
        auto palette = ColumnBiomes::create(dim, {"minecraft:desert", "minecraft:forest", "minecraft:plains"}, std::move(cells));
        require(palette.has_value(), "dimension palette");
        l.chunks.push_back({.pos = column, .saved_at = state.time, .biomes = std::move(*palette)});
        l.blocks.emplace_back(origin, (i == 0 ? blocks::stone() : registry_block(i == 1 ? "netherrack" : "end_stone")).raw());
        l.ticks.push_back({TickList::block, {origin, BlockType::other, 864 + i, -1, l.next_suborder++,
                                           registry_tick_target(registry_block("sand"))}});
        l.sequences.emplace_back("minecraft:blocks/stone", circuit::gameplay::RandomSequence{18 + i, 29 + i});
        auto& drop = l.entities.emplace_back(EntityKind::item);
        drop.id = EntityId{state.next_entity_id++};
        drop.uuid = {3, drop.id.value};
        drop.position = {-7.5, 65.5, 34.5};
        drop.last_tick = state.time;
        drop.item().stack = {items::stone, 2};
        drop.item().portal.cooldown = 298 + static_cast<int>(i);
    }
    canonicalize(state);
    return state;
}

anvil::ExportOptions output() {
    return {.expected_entity_namespace = world_id, .forced_chunks = {column},
            .write_dimensions = true, .other_forced = {{nether, column}, {end, column}}};
}

const anvil::ImportOptions input{.entity_namespace = world_id, .read_tick_targets = true, .read_dimensions = true};

CIRCUIT_TEST("Anvil isolates three same-position region and entity records with local ticks, streams and biome palettes") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Directory dir;
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto state = dimensions();
        const auto path = dir.root / "world";
        const auto saved = anvil::export_world(state, bundle, path, output());
        require(saved && saved->chunks == 3 && saved->regions == 3 && saved->entities == 3 && saved->scheduled_ticks == 3,
                saved ? "whole-world report" : saved.error());
        for (auto name : {"DIM-1", "DIM1"}) {
            require(fs::is_regular_file(path / name / "region/r.-1.0.mca") &&
                    fs::is_regular_file(path / name / "entities/r.-1.0.mca") &&
                    fs::is_regular_file(path / name / "data/chunks.dat") &&
                    fs::is_regular_file(path / name / "data/random_sequences.dat") &&
                    !fs::exists(path / name / "level.dat"), "one global level.dat, dimension-local records");
        }
        auto limited = input;
        limited.max_chunks = 2;
        require(!anvil::import_world(path, bundle, limited), "global budget includes every dimension");
        const auto read = anvil::import_world(path, bundle, input);
        require(read && read->report.unsupported.empty() && read->report.chunks == 3 && read->report.entities == 3 &&
                read->report.scheduled_ticks == 3 && read->state.next_entity_id == 4 &&
                read->report.forced_chunks == output().forced_chunks && read->report.other_forced == output().other_forced,
                read ? "all three sets of records" : read.error());
        for (const auto dim : {primary, nether, end}) {
            const auto& before = state.level(dim);
            const auto& after = read->state.level(dim);
            require(before.chunks.front().biomes == after.chunks.at(0).biomes && before.blocks == after.blocks &&
                    before.ticks == after.ticks && before.sequences == after.sequences, "column payload and clocks");
            const auto& first = before.entities.front();
            const auto& last = after.entities.at(0);
            require(first.uuid == last.uuid && first.id == last.id && first.item().portal == last.item().portal,
                    "world-wide logical ids, UUIDs and independent timers");
        }
        storage::Checkpoint checkpoint{id, std::string(portal_rules), 0, read->state, {}};
        require(storage::decode_checkpoint(storage::encode_checkpoint(checkpoint)) == checkpoint, "checkpoint all palettes");
        const auto copy = dir.root / "copy";
        require(anvil::export_world(read->state, bundle, copy, output()).has_value(), "export again");
        const auto again = anvil::import_world(copy, bundle, input);
        require(again && again->state == read->state, "stable second reload");
    }
}

CIRCUIT_TEST("Anvil keeps a configured spawner in every dimension") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Directory dir;
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        auto state = dimensions();
        constexpr BlockPos cage{-7, 70, 35};
        for (const auto dim : {primary, nether, end}) {
            auto& l = state.level(dim);
            const auto block = registry::find_block(bundle.schema.content_release, "spawner").value();
            l.blocks.emplace_back(cage, BlockState::registered(registry::block(block).default_state).raw());
            auto& box = l.block_entities.emplace_back(cage, BlockEntity{}).second;
            box.kind = BlockType::other;
            box.order = l.next_block_entity_order++;
            box.spawner = PassiveSpawner{{}, 31, 17, 200, 3, 5, 15, 2};
            box.spawner->mob = dim == nether ? SpawnerMob::blaze : SpawnerMob::silverfish;
        }
        canonicalize(state);
        const auto path = dir.root / "world";
        const auto saved = anvil::export_world(state, bundle, path, output());
        require(saved && saved->block_entities == 3, saved ? "three cages" : saved.error());
        auto active = input;
        active.read_mob_spawners = true;
        const auto read = anvil::import_world(path, bundle, active);
        require(read.has_value(), read ? "" : read.error());
        for (const auto dim : {primary, nether, end})
            require(read->state.level(dim).block_entities == state.level(dim).block_entities, "clock, target and place");
        const auto raw = anvil::import_world(path, bundle, input);
        require(raw && !raw->state.level(nether).block_entities.front().second.spawner, "opaque without activation");
    }
}

CIRCUIT_TEST("an export forgets a pending portal contact and says so") {
    // The contact can wait for good in a column without entity ticks.
    Directory dir;
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) for (int form = 0; form < 4; ++form) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        auto state = dimensions();
        auto& drop = state.level(form ? nether : end).entities.front();
        require(drop.kind == EntityKind::item, "a dropped item");
        const auto calm = drop;
        if (form == 0) drop.item().portal = {false, 0, true};
        else if (form == 1) drop.item().portal = {}, drop.item().portal.nether_entry = block_of(drop.position);
        else {
            drop = Entity{EntityKind::primed_tnt};
            drop.id = calm.id;
            drop.uuid = calm.uuid;
            drop.position = calm.position;
            drop.last_tick = calm.last_tick;
            drop.seeded = true;
            drop.tnt().fuse = 40;
            if (form == 3) drop.gateway_wait = 250;
            else {
                drop.gateway_cell = block_of(drop.position);
                drop.contact_kind = PortalContactKind::nether;
            }
        }
        const auto target = dir.root / std::format("contact-{}-{}", id, form);
        const auto report = anvil::export_world(state, bundle, target, output());
        require(report.has_value(), report ? "" : report.error());
        require(std::ranges::any_of(report->notes, [](const auto& n) { return n.contains("portal contact of 1 entities"); }) == (form < 3), "a note");
        const auto back = anvil::import_world(target, bundle, input);
        require(back.has_value(), back ? "" : back.error());
        const auto& saved = back->state.level(form ? nether : end).entities;
        require(saved.size() == 1 && !saved.front().gateway_cell && !saved.front().has_item_portal_state() &&
                saved.front().gateway_wait == (form == 3 ? 250 : 0), "the body stays, without a contact but with its cooldown");
    }
}

CIRCUIT_TEST("Anvil fails closed for mismatched dimensions, inter-level identity collisions and pending transfers") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Directory dir;
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto& previous = **BundleRegistry::select_for_replay(id, player_rules);
        const auto target = dir.root / "denied";
        const auto valid = dimensions();
        const auto reject = [&](const auto& state, const auto& options) {
            require(!anvil::export_world(state, bundle, target, options) && !fs::exists(target) &&
                    !fs::exists(target.string() + ".partial"), "failure never publishes an incomplete world");
        };
        require(!anvil::export_world(valid, previous, target, output()), "version name cannot activate v15");
        reject(valid, anvil::ExportOptions{.expected_entity_namespace = world_id});
        auto bad = output();
        bad.other_forced.push_back({end, column});
        reject(valid, bad);
        auto state = valid;
        auto& drop = state.level(end).entities.front();
        drop.item().portal = {true, 0, true};
        reject(state, output());
        state = valid;
        state.level(nether).entities.front().id = {1};
        reject(state, output());
        state = valid;
        state.level(nether).entities.front().uuid = {3, 1};
        reject(state, output());
        state = valid;
        state.level(nether).chunks.front().biomes = valid.level(primary).chunks.front().biomes;
        reject(state, output());
        state = valid;
        state.level(primary).blocks.front().second = UINT32_MAX;
        reject(state, output());
        state = valid;
        state.level(end).blocks.front().first.y = -1;
        reject(state, output());
    }
}
} // namespace
