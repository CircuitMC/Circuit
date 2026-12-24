// SPDX-License-Identifier: AGPL-3.0-only
#include "nested_fixture.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../storage/memory_fs.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/world_directory.hpp>

namespace {
using namespace circuit::test;
using namespace circuit::test::nested_fixture;
namespace runtime = circuit::runtime;
namespace storage = circuit::storage;

CIRCUIT_TEST("nested chest contents survive input replay, column recovery and fallback from a damaged generation") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(id);
        const auto stack = items.box();
        WorldDump start;
        start.next_entity_id = 1;
        start.entity_namespace = space;
        storage::Checkpoint saved{id, std::string(portal_rules), 13, start, {}};
        const Path root{"/nested"};
        MemoryFilesystem disk;
        storage::WorldDirectory writer(disk, root, id, saved.rules_id, space);
        writer.checkpoint(saved).value();
        auto server = runtime::server_engine_factory()(items.bundle, 13, {}, &start);
        auto oracle = circuit::oracle::oracle_engine_factory()(items.bundle, 13, {}, &start);
        Admissions admit;
        std::vector<TickInput> journal;
        const auto step = [&](std::vector<CommandBody> commands) {
            const TickInput input{server->time() + 1, admit(std::move(commands))};
            const auto raw = encode_tick_input(input);
            require(decode_tick_input(raw).value() == input, "input retains the exact component patch");
            writer.append(input, true).value();
            journal.push_back(input);
            auto strict = runtime::strict_engine_factory()(items.bundle, 13, {}, &saved.state);
            strict->advance(input.commands);
            server->advance(input.commands);
            oracle->advance(input.commands);
            saved.state = server->dump();
            require(saved.state == oracle->dump() && saved.state == strict->dump() &&
                    strict->trace() == oracle->trace() && strict->events() == oracle->events(), "continuous and restored state");
        };
        step({ticket(1, {}, 0)});
        step({place(origin, blocks::chest(Direction::north))});
        const auto charged = items.charged();
        step({InsertItem{origin, 4, stack}, InsertItem{origin, 5, charged}});
        const auto* chest = block_entity_at(saved.state, origin);
        require(chest && chest->slots.at(4) == stack, "the box reached the chest intact");
        require(chest->slots.at(5) == charged, "charge list and nested markers survive the input codec");
        const auto recover = [&](bool columns, bool damage) {
            auto copy = disk.crashed();
            if (damage) {
                const auto files = copy.list(root).value();
                const auto gen = std::ranges::find_if(files, [](const auto& name) { return name.starts_with("gen-"); });
                require(gen != files.end(), "published generation");
                auto* bytes = copy.bytes(root / *gen);
                require(bytes && !bytes->empty(), "nonempty generation");
                bytes->back() ^= std::byte{1};
            }
            storage::WorldDirectory reader(copy, root, id, saved.rules_id, space);
            const auto history = reader.recover().value().value();
            if (columns && !damage) {
                require(history.inputs.empty() && history.checkpoint.state == saved.state, "intact generation contains the box");
            } else {
                require(history.inputs == journal && history.checkpoint.state == start, "durable journal from the first checkpoint");
                if (damage) require(!history.notes.empty(), "reader reports automatic fallback");
            }
            auto replay = runtime::server_engine_factory()(items.bundle, 13, {}, &history.checkpoint.state);
            for (const auto& input : history.inputs) replay->advance(input.commands);
            require(replay->dump() == saved.state, "all nested values restored");
        };
        recover(false, false);
        writer.checkpoint_columns(saved).value();
        recover(true, false);
        recover(true, true);
    }
}
} // namespace
