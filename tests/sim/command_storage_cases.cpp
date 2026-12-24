// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/protocol/nbt.hpp>
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;
namespace protocol = circuit::protocol;

StorageValue payload(int n) {
    using protocol::nbt::Tag;
    protocol::Writer out;
    auto root = Tag::compound();
    root.set("counter", Tag::int_(n));
    protocol::nbt::write_network(out, root);
    return StorageValue::read(out.bytes()).value();
}

WorldDump initial_world() {
    WorldDump state;
    state.entity_namespace = circuit::entity::Uuid{31, 15};
    state.next_entity_id = 1;
    return state;
}

CIRCUIT_TEST("command storage publishes ordered prefix receipts and independent immutable snapshots in both engines") {
    const CommandStorage first{"z:test", payload(1)}, next{"z:test", payload(2)};
    const CommandStorage second{"a:other", payload(3)}, erase{"z:test", {}};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto initial = initial_world();
        auto strict = runtime::strict_engine_factory()(bundle, 31, {}, &initial);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 31, {}, &initial);
        auto whole = runtime::strict_engine_factory()(bundle, 31, {}, &initial);
        Admissions admit;
        const auto a = admit({first, ScoreMutation{ScoreMutation::Create{"x", "values"}}, first});
        const auto b = admit({second, erase});
        const auto tail = admit({erase, next});
        const auto one = strict->apply_command_prefix(a);
        const auto two = strict->apply_command_prefix(b);
        require(one == oracle->apply_command_prefix(a) && two == oracle->apply_command_prefix(b), "same prefixes");
        require(one.command_storage.size() == 2 && one.command_storage[0].admission == 1 &&
                one.command_storage[0].result && one.scores.size() == 1 && one.scores.front().admission == 2 &&
                one.command_storage[1].admission == 3 &&
                one.command_storage[1].result == std::unexpected(StorageError::unchanged), "mixed admissions");
        require(two.command_storage.size() == 2 && two.command_storage[0].admission == 4 &&
                two.command_storage[1].admission == 5 && two.command_storage[1].result, "only new receipts");
        for (auto* engine : {strict.get(), oracle.get()}) {
            bool denied{};
            try { (void)engine->storage_snapshot(); } catch (const std::logic_error&) { denied = true; }
            require(denied, "no snapshot during prefix");
            denied = false;
            try { (void)engine->storage_updates(); } catch (const std::logic_error&) { denied = true; }
            require(denied, "no partially committed updates");
            engine->advance(tail);
        }
        auto all = a;
        all.insert(all.end(), b.begin(), b.end());
        all.insert(all.end(), tail.begin(), tail.end());
        whole->advance(all);
        const auto saved = strict->dump();
        const auto& entries = saved.command_storage.image();
        require(entries == CommandStore::Image{second, next} && one.command_storage.front().command == first,
                "sorted image and retained earlier assignment");
        auto blank = saved;
        blank.command_storage = {};
        require(first_difference(saved, blank) == "command storage" && digest(saved) != digest(blank), "independent state");
        for (auto* engine : {oracle.get(), whole.get()}) {
            require(engine->dump() == saved && engine->trace() == strict->trace() && engine->events() == strict->events() &&
                    engine->changes() == strict->changes() && engine->persistence() == strict->persistence() &&
                    std::ranges::equal(engine->storage_updates(), strict->storage_updates()), "same ordered execution");
        }
        const auto updates = strict->storage_updates();
        require(updates.size() == 6 && updates[4].admission == 6 && updates[4].result == std::unexpected(StorageError::unchanged) &&
                updates[5].admission == 7 && of_kind(strict->trace(), TraceKind::command_rejected).size() == 2,
                "complete prefix and tail exactly once");
        const auto remove = admit({erase, CommandStorage{"a:other", {}}});
        for (auto factory : {runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
            auto loaded = factory(bundle, 31, {}, &saved);
            require(loaded->storage_updates().empty() && loaded->storage_snapshot() == saved.command_storage, "cold load");
            loaded->advance({});
            require(loaded->storage_updates().empty() && loaded->storage_snapshot() == saved.command_storage, "quiet tick");
            loaded->advance(remove);
            require(loaded->storage_updates().size() == 2 && loaded->storage_snapshot().empty() &&
                    loaded->score_snapshot() == saved.scores && loaded->changes().world && loaded->persistence().world &&
                    entries == CommandStore::Image{second, next}, "deletion dirties global state and preserves the old snapshot");
        }
    }
}

CIRCUIT_TEST("command storage rejects inactive rules and invalid images before mutating a world") {
    for (auto id : {"java-1.21.4", "java-1.21.8"})
        for (auto rules : {player_rules, portal_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay(id, rules);
            for (auto make : {runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
                auto state = initial_world();
                auto engine = make(bundle, 31, {}, &state);
                const auto before = engine->dump();
                const auto input = Admissions{}({SetGameRule{"randomTickSpeed", 0},
                    CommandStorage{rules == portal_rules ? "bad" : "a:ok", payload(7)}});
                bool denied = false;
                try { (void)engine->apply_command_prefix(input); } catch (const std::invalid_argument&) { denied = true; }
                require(denied && !engine->time() && engine->dump() == before && engine->storage_updates().empty(), "atomic refusal");
                state.command_storage = StorageSnapshot({{"a:ok", rules == portal_rules ? StorageValue{} : payload(7)}});
                denied = false;
                try { (void)make(bundle, 31, {}, &state); } catch (const std::invalid_argument&) { denied = true; }
                require(denied, "reject empty stored entry or inactive image");
            }
        }
}

CIRCUIT_TEST("command storage enforces total size and entry budgets atomically across replacement and restore") {
    using protocol::nbt::Tag;
    const auto large = [](std::size_t n) {
        protocol::Writer out;
        auto root = Tag::compound();
        root.set("x", Tag::byte_array(std::vector<std::int8_t>(n - 10)));
        protocol::nbt::write_network(out, root);
        require(out.size() == n, "exact size");
        return StorageValue::read(out.bytes());
    };
    const auto full = large(StorageValue::max_bytes).value();
    require(!large(StorageValue::max_bytes + 1), "single value limit");
    const auto small = payload(1);
    CommandStore store;
    static_assert(CommandStore::max_bytes % StorageValue::max_bytes == 0);
    for (std::size_t i = 0; i < CommandStore::max_bytes / StorageValue::max_bytes; ++i)
        store.apply({"x:" + std::to_string(i), full}).value();
    const auto exact = store.image();
    require(store.apply({"z:x", small}) == std::unexpected(StorageError::capacity) && store.image() == exact,
            "aggregate limit");
    auto invalid = exact;
    invalid.push_back({"z:x", small});
    require(!store.restore(invalid) && store.image() == exact, "atomic restore");
    require(store.apply({"x:0", small}) && store.apply({"z:x", small}) &&
            store.apply({"x:0", full}) == std::unexpected(StorageError::capacity) && store.get("x:0") == small,
            "charge the difference on replacement");
    require(store.restore({}) && store.image().empty(), "clear");
    for (std::size_t i = 0; i < CommandStore::max_entries; ++i)
        store.apply({"x:" + std::to_string(i), small}).value();
    require(store.apply({"z:x", small}) == std::unexpected(StorageError::capacity) && store.apply({"x:1", payload(2)}) &&
            store.apply({"x:0", {}}) && store.get("x:0").empty() && store.apply({"z:x", small}), "reuse released capacity");
}

CIRCUIT_TEST("a draft over a store answers and limits like a copy of it") {
    CommandStore live;
    for (std::size_t i = 0; i < CommandStore::max_entries - 1; ++i) live.apply({"x:" + std::to_string(i), payload(1)}).value();
    const auto untouched = live.image();
    auto draft = CommandStore::over(live);
    auto copy = live;
    const std::vector<CommandStorage> writes{{"x:7", payload(1)}, {"x:7", payload(9)}, {"a:first", {}}, {"z:last", payload(3)},
                                             {"z:more", payload(3)}, {"x:7", {}}, {"x:7", {}}, {"a:first", payload(4)},
                                             {"z:last", {}}, {"x:7", payload(1)}, {"z:more", payload(3)}};
    for (const auto& write : writes) {
        require(draft.apply(write) == copy.apply(write) && draft.get(write.id) == copy.get(write.id), write.id);
        require(draft.image() == copy.image(), "after " + write.id);
        auto second = draft;
        require(second.apply({"x:9", payload(2)}) && draft.image() == copy.image(), "a copy of a draft is its own");
    }
    require(live.image() == untouched && draft.owns("x:7") && !draft.owns("x:8"), "the store itself is not written");
}
} // namespace
