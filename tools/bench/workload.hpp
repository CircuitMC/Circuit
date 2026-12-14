// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/replay.hpp>
#include <circuit/runtime/engine.hpp>
#include <string>
#include <string_view>

namespace circuit::bench {

// Only the benchmark's setup batches may exceed the normal replay limit.
// iso_hopper_16 places and fills its containers with 18,944 commands at tick 2.
inline constexpr std::size_t max_setup_batch = 18'944;
inline constexpr contracts::Tick max_ticks = 10'000;

struct Floor {
    std::int32_t y;
    gameplay::BlockState state;
};

struct Workload {
    contracts::VersionBundle bundle;
    runtime::EngineOptions options;
    std::optional<Floor> floor;
    contracts::Tick settle{};
    // Every tick from 1 through the measurement window, including empty ticks.
    contracts::ReplayLog replay;
    std::size_t peak{};
};

// These functions materialize and round-trip all inputs before execution.
// They throw on malformed or unsupported workloads.
Workload constructed(const contracts::VersionBundle& bundle, std::string_view text, contracts::Tick ticks);
Workload recorded(const contracts::VersionBundle& bundle, std::string_view text, contracts::Tick ticks);

// The workload must outlive the engine. No measured command has run yet.
std::unique_ptr<runtime::Engine> prepare(const Workload& workload, const runtime::EngineFactory& factory);
void check_tick(const runtime::Engine& engine, const contracts::TickInput& input);

struct Work {
    std::size_t commands{}, events{}, blocks{}, block_entities{}, entities{}, scheduled{}, draws{};

    void add(const Work& tick);
    [[nodiscard]] std::string fields() const;
};

// Count the raw draws in the trace, including rejected bounded samples.
Work tick_work(const runtime::Engine& engine, const contracts::TickInput& input);

} // namespace circuit::bench
