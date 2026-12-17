// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/world_directory.hpp>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
namespace protocol = circuit::protocol;
using namespace storage::detail;
using storage::Checkpoint;
using storage::WorldDirectory;
using protocol::Bytes;
constexpr auto ow = DimensionId::overworld;
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};
constexpr circuit::entity::Uuid ns{71, 83};
constexpr ChunkKey left{ow, {}}, right{ow, {1, 0}};
constexpr BlockPos pos{1, 0, 0};
const Path root = "/hoppers";

Checkpoint sample(const char* id) {
    Checkpoint c{id, std::string(player_rules), 7, {}, {}};
    c.state.entity_namespace = ns;
    c.state.next_entity_id = 2;
    auto& level = c.state.level(ow);
    level.chunks.push_back({left.pos, 1, ChunkLevel::unloaded, 34, 34});
    level.blocks.emplace_back(pos, blocks::hopper().raw());
    level.block_entities.emplace_back(pos, BlockEntity{BlockType::hopper, level.next_block_entity_order++,
                                                       std::vector<ItemStack>(5), -1});
    auto& drop = level.entities.emplace_back();
    drop.position = {2.5, 0, 1};
    drop.id = {1};
    drop.uuid = {39, 45};
    drop.item().stack = {items::stone, 1};
    drop.item().health = c.bundle_id == "java-1.21.4" ? 0 : 5;
    drop.item().command_summon = true;
    return c;
}

Bytes reseal(Bytes bytes) {
    bytes.resize(bytes.size() - 32);
    const auto hex = storage::sha256_hex(bytes);
    for (std::size_t i = 0; i < hex.size(); i += 2) bytes.push_back(std::byte(std::stoi(hex.substr(i, 2), nullptr, 16)));
    return bytes;
}

CIRCUIT_TEST("pending hopper marker surrounds the item origin and never reinterprets a saved byte") {
    for (auto id : releases) {
        auto c = sample(id);
        auto& level = c.state.level(ow);
        const auto bytes = storage::encode_checkpoint(c);
        require(bytes.at(11) == std::byte{60} && bytes.at(15) == std::byte{59} && bytes.at(19) == std::byte{55} &&
                storage::decode_checkpoint(bytes) == c, "outermost marker on a player checkpoint");
        auto stripped = bytes;
        stripped.erase(stripped.begin() + 8, stripped.begin() + 12);
        require(!storage::decode_checkpoint(reseal(stripped)), "hidden marker");
        auto doubled = bytes;
        doubled.insert(doubled.begin() + 8, bytes.begin() + 8, bytes.begin() + 12);
        require(!storage::decode_checkpoint(reseal(doubled)), "duplicate marker");
        auto swapped = bytes;
        std::swap(swapped.at(11), swapped.at(15));
        require(!storage::decode_checkpoint(reseal(swapped)), "wrong order");
        level.entities.clear();
        auto bad_base = storage::encode_checkpoint(c);
        bad_base.at(15) = std::byte{54};
        require(!storage::decode_checkpoint(reseal(bad_base)), "not available to identity worlds");
        for (int i = 0; i < 256; ++i) {
            level.block_entities.front().second.cooldown = static_cast<std::int16_t>(i);
            const auto old = storage::encode_checkpoint(c);
            require(old.at(11) == std::byte{55} && old == encode_header(c, {55}) && storage::decode_checkpoint(old) == c,
                    "every historical byte remains unmarked");
        }
        require(!storage::decode_checkpoint(encode_header(c, {.base = 55, .pending_hoppers = true})), "unused marker");
    }
}

CIRCUIT_TEST("pending hopper format validates timers, slots, ownership and prior ticks") {
    for (auto id : releases) {
        const auto valid = sample(id);
        const auto format = saving_format(valid).value();
        const auto invalid = [&](auto modify) {
            auto c = valid;
            auto& level = c.state.level(ow);
            modify(level, level.block_entities.front().second);
            require(!saving_format(c) && !storage::decode_checkpoint(encode_header(c, format)), "writer and reader reject");
            MemoryFilesystem fs;
            WorldDirectory dir(fs, root, id, c.rules_id, ns);
            require(!dir.checkpoint(c) && !dir.checkpoint_columns(c) && !fs.exists(root / "manifest"), "no invalid generation");
        };
        invalid([](auto&, auto& be) { be.cooldown = -2; });
        invalid([](auto&, auto& be) { be.cooldown = 256; });
        invalid([](auto&, auto& be) { be.ticked = 1; });
        invalid([](auto&, auto& be) { be.slots.pop_back(); });
        invalid([](auto& level, auto&) { level.blocks.clear(); });
        invalid([](auto& level, auto&) { level.blocks.front().second = blocks::chest().raw(); });
        auto legacy = valid;
        legacy.state.level(ow).entities.clear();
        legacy.rules_id = std::string(identity_rules);
        require(!saving_format(legacy), "identity-only world");
        legacy.rules_id = std::string((**BundleRegistry::select_for_simulation(id)).rules->id);
        legacy.state.entity_namespace.reset();
        require(!saving_format(legacy), "legacy world");
        auto wrong = valid;
        wrong.state.level(ow).block_entities.front().second.kind = BlockType::chest;
        require(!saving_format(wrong), "negative timer on another kind");
        const auto bytes = encode_column(valid.state.overworld(), 55);
        auto payload = valid.state.overworld();
        payload.next_block_entity_order = 0; // Level metadata belongs to the generation header.
        require(bytes.at(11) == std::byte{60} && bytes.at(15) == std::byte{59} &&
                decode_column(bytes, left, 55) == payload, "local markers");
        const std::array sentinel{std::byte{255}, std::byte{255}};
        const auto found = std::ranges::search(bytes, sentinel);
        require(!found.empty(), "signed -1 field");
        const auto offset = static_cast<std::size_t>(found.begin() - bytes.begin());
        auto broken = bytes;
        broken[offset + 1] = std::byte{254};
        require(!decode_column(broken, left, 55), "timer below -1");
        broken[offset] = std::byte{1};
        require(!decode_column(broken, left, 55), "timer above 255");
        broken[offset] = std::byte{0};
        require(!decode_column(broken, left, 55), "redundant timer marker");
        broken.resize(offset + 1);
        require(!decode_column(broken, left, 55), "truncated timer");
    }
}

CIRCUIT_TEST("pending hopper snapshots require the matching block in section cache input") {
    for (auto id : releases) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        auto c = sample(id);
        const auto expected = storage::encode_checkpoint(c);
        c.state.level(ow).blocks.clear();
        const auto sy = static_cast<std::size_t>((pos.y - bundle.world.min_y) >> 4);
        std::vector<std::vector<storage::ColumnSections>> levels{{storage::ColumnSections(sy + 1)}};
        storage::SectionCache cache;
        const auto encode = [&] { return storage::encode_checkpoint(c, levels, bundle, &cache); };
        bool refused = false;
        try { (void)encode(); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "missing section");
        auto section = std::make_shared<storage::SectionBlocks>();
        (*section)[section_local_index(pos)] = blocks::hopper();
        levels.front().front()[sy] = section;
        require(encode() == expected && encode() == expected && cache.size() == 1, "same checkpoint with cached terrain");
    }
}

CIRCUIT_TEST("pending hopper generation keeps clean columns and refuses hidden timers") {
    for (auto id : releases) {
        auto c = sample(id);
        auto& l = c.state.level(ow);
        l.chunks.push_back({right.pos, 1, ChunkLevel::unloaded, 34, 34});
        l.blocks.emplace_back(BlockPos{16, 0, 0}, blocks::hopper().raw());
        l.block_entities.emplace_back(BlockPos{16, 0, 0}, BlockEntity{BlockType::hopper, l.next_block_entity_order++,
                                                                    std::vector<ItemStack>(5), 255});
        MemoryFilesystem fs;
        std::set<std::string> damaged;
        const std::set<ChunkKey> none, changed{left};
        const auto stage = [&](const ColumnIndex& old, const std::set<ChunkKey>* dirty) {
            auto g = stage_columns(fs, root, 1, c, old, dirty, damaged).value();
            ColumnIndex loaded;
            bool unsupported{};
            require(load_columns(fs, root, 1, g.bytes, 55, loaded, unsupported, damaged) == c &&
                    !unsupported && loaded == g.columns && damaged.empty(), "complete attached snapshot");
            return g;
        };
        const auto first = stage({}, nullptr);
        const auto writes = fs.writes().size();
        const auto reused = stage(first.columns, &none);
        require(reused.bytes == first.bytes && writes == fs.writes().size(), "no column rewritten");
        // Hide 60 in a correctly sealed header while leaving the column and its hash intact.
        protocol::Reader r(first.bytes);
        const auto prefix = r.raw(16).value();
        const auto raw = r.raw(r.length(first.bytes.size()).value()).value();
        Bytes header(raw.begin(), raw.end());
        require(header.at(11) == std::byte{60} && header.at(15) == std::byte{59}, "global markers");
        header.erase(header.begin() + 8, header.begin() + 12);
        protocol::Writer w;
        w.raw(prefix).prefixed_bytes(reseal(header)).raw(r.rest());
        ColumnIndex loaded;
        bool unsupported{};
        require(!load_columns(fs, root, 1, w.bytes(), 55, loaded, unsupported, damaged) && unsupported && damaged.empty(),
                "missing mandatory marker blocks fallback");
        l.block_entities.front().second.cooldown = 0;
        const auto current = stage(reused.columns, &changed);
        const auto column = [&](ChunkKey key) { return fs.read_file(root / column_name(current.columns.at(key))).value(); };
        require(current.columns.at(left) != first.columns.at(left) && current.columns.at(right) == first.columns.at(right) &&
                column(left).at(11) == std::byte{59} && column(right).at(11) == std::byte{55},
                "only the timer column changed and only the command marker remains");
    }
}

CIRCUIT_TEST("pending hopper physical damage permits recovery from a valid prior generation") {
    for (auto id : releases) for (bool columns : {false, true}) {
        auto c = sample(id);
        const auto older = c;
        MemoryFilesystem fs;
        {
            WorldDirectory dir(fs, root, id, c.rules_id, ns);
            const auto save = [&] { return columns ? dir.checkpoint_columns(c) : dir.checkpoint(c); };
            save().value();
            dir.append({1, {}}, true).value();
            c.state.time = 1;
            save().value();
        }
        auto crash = fs.crashed();
        const auto name = columns ? "gen-00000000000000000001-0000000002.bin" : "ckpt-00000000000000000001-0000000002.bin";
        auto* bytes = crash.bytes(root / name);
        require(bytes && !bytes->empty(), "current generation present");
        bytes->back() ^= std::byte{1};
        const auto result = WorldDirectory(crash, root, id, c.rules_id, ns).recover().value().value();
        require(result.checkpoint == older && result.inputs == std::vector<TickInput>{{1, {}}} && !result.notes.empty(),
                "valid older timer and complete WAL");
    }
}

CIRCUIT_TEST("pending hopper WAL replays first transfer across both checkpoint layouts") {
    for (auto id : releases) for (bool columns : {false, true}) {
        Checkpoint c{id, std::string(player_rules), 7, {}, {}};
        c.state.entity_namespace = ns;
        c.state.next_entity_id = 1;
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, c.seed, {}, &c.state);
        MemoryFilesystem fs;
        WorldDirectory dir(fs, root, id, c.rules_id, ns);
        const auto save = [&] { return columns ? dir.checkpoint_columns(c) : dir.checkpoint(c); };
        save().value();
        Admissions admit;
        for (Tick tick = 1; tick <= 5; ++tick) {
            TickInput input{tick, {}};
            if (tick == 1) input.commands = admit({AddTicket{1, {}, 0, TicketType::player_loading}});
            if (tick == 2) input.commands = admit({place(pos, blocks::hopper()), place({1, -1, 0}, blocks::chest()),
                                                   insert(pos, 0, items::stone, 1)});
            if (tick == 4) input.commands = admit({ticket(2, {}, 0)});
            dir.append(input, true).value();
            auto crash = fs.crashed();
            const auto saved = WorldDirectory(crash, root, id, c.rules_id, ns).recover().value().value();
            require(saved.checkpoint == c && saved.inputs == std::vector{input} && saved.notes.empty(), "durable input and timer");
            auto engine = circuit::runtime::strict_engine_factory()(bundle, c.seed, {}, &saved.checkpoint.state);
            engine->advance(saved.inputs.front().commands);
            oracle->advance(input.commands);
            c.state = engine->dump();
            require(c.state == oracle->dump() && engine->trace() == oracle->trace() &&
                    engine->persistence() == oracle->persistence(), "replay matches uninterrupted execution");
            if (tick >= 2) {
                const auto* be = block_entity_at(c.state, pos);
                require(be && be->cooldown == (tick < 4 ? -1 : tick == 4 ? 8 : 7), "no extra delay");
            }
            dir.mark_dirty(tick, engine->persistence().columns);
            save().value();
        }
    }
}
} // namespace
