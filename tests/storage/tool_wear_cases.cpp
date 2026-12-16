// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/world_directory.hpp>

namespace {
using namespace circuit::test;
using circuit::storage::WorldDirectory;

CIRCUIT_TEST("tool wear replays charged and spared mining and block use through both WAL and checkpoint recovery") {
    constexpr PlayerKey key{4, 2};
    constexpr BlockPos pos{0, 0, 1};
    constexpr auto ow = DimensionId::overworld;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_simulation(version);
        const auto pumpkin = BlockState::registered(registry::state_of(*registry::find_block(b.schema.content_release, "pumpkin"), {}).value());
        const std::string rules(b.rules->id);
        const auto strict = circuit::runtime::strict_engine_factory();
        auto engine = strict(b, 7, {}, nullptr);
        auto reference = circuit::oracle::oracle_engine_factory()(b, 7, {}, nullptr);
        const auto remaining = static_cast<std::uint16_t>(items::info(items::shears)->max_damage - 1);
        const auto last = named(items::shears, 1, "Garden", remaining, b.protocol);
        Admissions admit;
        MemoryFilesystem fs;
        WorldDirectory dir(fs, "/wear", version, rules);
        dir.checkpoint({version, rules, 7, engine->dump(), {}}).value();
        ReplayLog replay{version, rules, 7, {}, std::string(b.rules->block_registry)};
        const auto step = [&](std::vector<CommandBody> batch) {
            const TickInput input{engine->time() + 1, admit(std::move(batch))};
            replay.ticks.push_back(input);
            dir.append(input, true).value();
            engine->advance(input.commands);
            reference->advance(input.commands);
            require(engine->dump() == reference->dump() && engine->events() == reference->events(), "oracle agrees");
            dir.mark_dirty(input.tick, engine->persistence().columns);
        };
        step({ticket(1, {}, 1)});
        for (const bool mine : {false, true}) {
            for (const bool spared : {true, false}) {
                PlayerUse use{key, 36, pos, Direction::up, Direction::north, Direction::north, false, true, 3, 3};
                use.spared = spared;
                const PlayerBreak dig{key, pos, true, 36, spared};
                step({SetPlayerSlot{key, 36, last}, place(pos, pumpkin), mine ? CommandBody{dig} : CommandBody{use}});
                require(engine->block(ow, pos) != pumpkin &&
                        engine->player(key).value_or(PlayerInventory{}).slots[36] == (spared ? last : ItemStack{}),
                        "successful tool action either retains or breaks the tool");
                const auto check = [&](bool wal) {
                    auto copy = fs.crashed();
                    const auto saved = WorldDirectory(copy, "/wear", version, rules).recover().value().value();
                    require(saved.notes.empty() && saved.inputs.empty() != wal, "exact recovery path");
                    if (wal) require(saved.inputs.back() == replay.ticks.back(), "the journal stores the actual exemption");
                    auto restored = strict(b, 7, {}, &saved.checkpoint.state);
                    for (const auto& row : saved.inputs) restored->advance(row.commands);
                    require(restored->dump() == engine->dump(), "recovery preserves the result without a session draw");
                    // An empty inventory with no avatar can be omitted.
                    const auto slot = restored->player(key).value_or(PlayerInventory{}).slots[36];
                    const auto expected = spared ? last : ItemStack{};
                    require(slot == expected && slot.components.hash() == expected.components.hash(),
                            "the component belongs to the surviving stack");
                };
                check(true);
                dir.checkpoint_columns({version, rules, 7, engine->dump(), {}}).value();
                check(false);
            }
        }
        require(decode_replay(encode_replay(replay).value()).value() == replay, "both exemption bits round trip");
    }
}
} // namespace
