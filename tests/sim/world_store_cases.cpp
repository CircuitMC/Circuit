// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/runtime/world_store.hpp"
#include "../support/check.hpp"
#include <circuit/contracts/version.hpp>
#include <array>
#include <bit>
#include <cstdint>
#include <optional>
#include <random>
#include <stdexcept>
#include <vector>

namespace {
using namespace circuit;
using namespace circuit::gameplay;
using circuit::test::require;
using runtime::detail::Section;

std::vector<BlockState> distinct_states() {
    std::vector<BlockState> states;
    for (std::uint32_t id = 1; id <= registry_state_count() && states.size() < 4097; ++id)
        if (auto state = BlockState::decode(BlockState::registered(id).raw())) states.push_back(*state);
    require(states.size() == 4097, "enough distinct valid registry states to fill a section and replace a cell");
    return states;
}

LevelDump dump(const Section& section) {
    LevelDump level;
    section.append_blocks({-16, -64, 32}, level);
    return level;
}
} // namespace

CIRCUIT_TEST("writable section grows through every width without losing a packed index") {
    Section section;
    std::array<BlockState, 4096> expected{};
    const auto verify = [&] {
        const auto view = section.view();
        for (unsigned i = 0; i < expected.size(); ++i)
            require(view.at(i) == expected[i], "the packed section agrees with the dense one");
    };
    require(section.view().bits == 0 && !section.ticks_randomly(), "uniform air");
    verify();
    const auto states = distinct_states();
    for (unsigned i = 0; i < expected.size(); ++i) {
        const auto index = (i * 277) % 4096; // visit every cell, crossing word and section rows
        expected[index] = states[i];
        section.write(index, states[i], [] {});
        require(section.view().bits == std::bit_width(std::min(i + 1, 4095u)), "minimum width as the palette fills");
        if (std::has_single_bit(i + 1) || std::has_single_bit(i)) verify();
    }
    expected.back() = states.back();
    section.write(4095, states.back(), [] {});
    require(section.view().bits == 12, "a full palette can replace a state without a thirteenth bit");
    verify();
}

CIRCUIT_TEST("writable section invalidates the cursor before palette changes and unload") {
    Section section;
    std::optional<SectionView> cursor = section.view();
    auto write_new = [&](unsigned i, BlockState state) {
        const auto before = cursor->at(i);
        section.write(i, state, [&] {
            require(cursor && cursor->at(i) == before, "the old view is still valid when dropped");
            cursor.reset();
        });
        require(!cursor, "the old cursor was dropped");
        cursor = section.view();
        require(cursor->at(i) == state, "the next read sees the write");
    };
    write_new(0, blocks::stone());
    write_new(1, blocks::glass());
    write_new(2, blocks::obsidian()); // a fourth entry, still two bits
    for (int i = 0; i < 2; ++i) section.write(0, blocks::glass(), [&] { cursor.reset(); });
    require(cursor && cursor->at(0) == blocks::glass(), "an in-place change and a no-op keep the cursor");
    write_new(1, blocks::wheat()); // reuse an entry while both glass cells remain addressable
    require(cursor->at(0) == blocks::glass() && section.view().bits == 2, "a retired slot can be reused");
    const auto saved = dump(section);
    const auto unloaded = section.unload([&] {
        require(cursor && cursor->at(1) == blocks::wheat(), "drop before transferring the storage");
        cursor.reset();
    });
    require(!cursor && section.view().bits == 0, "the old slot has no borrowed blocks");
    require(dump(unloaded) == saved && unloaded.ticks_randomly(), "unloading preserves the section for a reload");
}

CIRCUIT_TEST("writable section keeps random tick counts and normalizes air like the oracle") {
    Section section;
    for (unsigned i : {0u, 4095u, 4095u}) section.write(i, blocks::wheat(), [] {});
    section.write(0, blocks::cave_air(), [] {});
    require(section.ticks_randomly() && section.view().at(0) == blocks::air(), "one randomly ticking block remains");
    section.write(4095, blocks::void_air(), [] {});
    require(!section.ticks_randomly() && dump(section).blocks.empty(), "no remaining blocks or random ticks");
}

CIRCUIT_TEST("writable section emits canonical blocks independently of insertion order") {
    const std::array<contracts::BlockPos, 4> positions{{{-16, -64, 47}, {-16, -63, 32}, {-15, -64, 32}, {-1, -49, 47}}};
    const std::array states{blocks::stone(), blocks::glass(), blocks::wheat(), blocks::obsidian()};
    Section forward, reverse;
    LevelDump expected;
    for (unsigned i = 0; i < positions.size(); ++i) {
        const auto j = positions.size() - i - 1;
        forward.write(contracts::section_local_index(positions[i]), states[i], [] {});
        reverse.write(contracts::section_local_index(positions[j]), states[j], [] {});
        expected.blocks.emplace_back(positions[i], states[i].raw());
    }
    require(dump(forward) == expected && dump(reverse) == expected, "non-air blocks in absolute BlockPos order");
}

CIRCUIT_TEST("writable section rejects invalid writes before touching the cursor") {
    Section section;
    const auto rejected = [&](unsigned i, BlockState state) {
        try {
            section.write(i, state, [] { throw std::runtime_error("unexpected cursor drop"); });
        } catch (const std::logic_error&) {
            return true;
        }
        return false;
    };
    require(rejected(4096, blocks::stone()), "index outside the section");
    require(rejected(0, BlockState::unloaded_sentinel()), "unloaded is a read sentinel");
    require(section.view().bits == 0 && dump(section).blocks.empty(), "rejected writes changed nothing");
}

CIRCUIT_TEST("a section names the cells of the wanted states like a full scan") {
    const auto states = distinct_states();
    std::mt19937 random(11);
    for (const unsigned kinds : {1U, 2U, 7U, 40U}) {
        Section section;
        const auto verify = [&](unsigned modulus) {
            const auto wanted = [&](BlockState s) { return s.raw() % modulus == 0; };
            std::vector<std::uint32_t> expected, found;
            const auto view = section.view();
            for (std::uint32_t i = 0; i < 4096; ++i)
                if (wanted(view.at(i))) expected.push_back(i);
            section.visit(wanted, [&](std::uint32_t i) { found.push_back(i); });
            require(found == expected, "the same cells in the same order");
        };
        verify(1);
        verify(blocks::stone().raw());
        // Air returns to some cells, so that slots lose their last block.
        for (int round = 0; round < 6000; ++round) {
            const auto state = random() % 3 ? states[random() % kinds] : blocks::air();
            section.write(random() % 4096, state, [] {});
            if (round % 500 == 0)
                for (const unsigned modulus : {1U, 2U, 3U, 1000003U}) verify(modulus);
        }
    }
}

CIRCUIT_TEST("a column that was let go is not found again among the last ones") {
    using runtime::detail::ColumnStore;
    const contracts::WorldShape shape = (*contracts::BundleRegistry::select_for_simulation("java-1.21.8"))->world;
    LevelDump level;
    level.dimension = contracts::DimensionId::overworld;
    // Sixteen columns apart they compete for one place.
    const std::array<contracts::ChunkPos, 3> places{{{1, 1}, {17, 1}, {1, -15}}};
    for (const auto at : places)
        level.chunks.push_back({.pos = at, .level = ChunkLevel::entity_ticking, .load = 31, .simulation = 31});
    const ColumnStore live(shape, level);
    ColumnStore store(shape);
    for (int round = 0; round < 3; ++round) {
        for (const auto at : places) require(!store.generation(at), "not there yet");
        for (const auto at : places) store.share(at, live);
        for (const auto at : places) require(store.generation(at) && store.record(at)->pos == at, "each its own column");
        store.forget(places[0]);
        require(!store.generation(places[0]) && !store.record(places[0]), "let go");
        require(store.generation(places[1]) && store.generation(places[2]), "the others stay");
        store.forget(places[1]);
        store.forget(places[2]);
    }
}
