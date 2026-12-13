// SPDX-License-Identifier: AGPL-3.0-only
#include "workload.hpp"
#include "../../tests/oracle/oracle_engine.hpp"
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <numeric>
#include <stdexcept>

namespace {
using namespace circuit;
using namespace circuit::contracts;
using namespace circuit::gameplay;
using Clock = std::chrono::steady_clock;

struct Work {
    std::size_t commands{}, events{}, blocks{}, block_entities{}, entities{}, scheduled{}, draws{};

    void observe(const runtime::Engine& engine, const TickInput& input) {
        bench::check_tick(engine, input);
        commands += input.commands.size();
        events += engine.events().size();
        blocks += engine.changes().blocks.size();
        block_entities += engine.changes().block_entities.size();
        entities += engine.changes().entities.size();
        for (const auto& r : engine.trace()) {
            if (r.kind == TraceKind::tick_executed) ++scheduled;
            if (r.kind == TraceKind::level_random_draw) draws += r.a;
        }
    }
};

void compare(const runtime::Engine& live, const runtime::Engine& restored) {
    const auto a = live.dump(), b = restored.dump();
    if (live.time() != restored.time() || a != b || digest(a) != digest(b) || live.trace() != restored.trace()
        || live.events() != restored.events() || live.changes() != restored.changes()
        || live.persistence() != restored.persistence())
        throw std::runtime_error(std::format("restart differs at tick {}", live.time()));
}

std::string timings(std::vector<std::int64_t>& ns) {
    std::string raw;
    for (const auto sample : ns) {
        if (!raw.empty()) raw += ',';
        raw += std::to_string(sample);
    }
    std::ranges::sort(ns);
    const auto percentile = [&](unsigned p) { return ns[(ns.size() * p + 99) / 100 - 1] / 1e6; };
    const auto mean = std::accumulate(ns.begin(), ns.end(), 0.0) / ns.size() / 1e6;
    return std::format(" mean={:.9f} p50={} p95={} p99={} max={} samples_ns={}",
                       mean, percentile(50), percentile(95), percentile(99), ns.back() / 1e6, raw);
}

void run(const bench::Workload& w, bool measure, const std::string& filename, const std::string& fingerprint) {
    const auto factory = oracle::oracle_engine_factory();
    auto engine = bench::prepare(w, factory);
    std::unique_ptr<runtime::Engine> restart;
    std::string baseline;
    {
        const auto state = engine->dump();
        const auto& level = state.overworld();
        const auto loaded = std::ranges::count_if(level.chunks, [](const auto& c) { return c.level != ChunkLevel::unloaded; });
        baseline = std::format("start={:016x} loaded={} tickets={} presences={} initial_blocks={} random={} random_tick={}",
                               digest(state), loaded, state.tickets.size(), level.presences.size(),
                               level.blocks.size(), level.random, level.random_tick);
        if (!measure) {
            restart = factory(w.bundle, w.replay.seed, w.options, &state);
            const auto read = restart->dump();
            if (read != state || digest(read) != digest(state)) throw std::runtime_error("restart lost initial state");
        }
    }

    Work work;
    const auto window = std::span(w.replay.ticks).subspan(w.settle);
    std::vector<std::int64_t> ns;
    if (measure) ns.reserve(window.size());
    for (const auto& input : window) {
        if (measure) {
            const auto before = Clock::now();
            engine->advance(input.commands);
            const auto elapsed = Clock::now() - before;
            ns.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count());
        } else {
            engine->advance(input.commands);
            restart->advance(input.commands);
            compare(*engine, *restart);
        }
        work.observe(*engine, input);
    }

    const auto final = engine->dump();
    std::cout << std::format("{} wl={} version={} engine=oracle mode={} workers=1 trace=full seed={} rules={} packs=none input={}"
                             " settle={} ticks={} peak={} {} commands={} events={} blocks={} block_entities={} entities={}"
                             " scheduled={} draws={} end_random={} end_random_tick={} digest={:016x}",
                             measure ? "RUN" : "CHECK", filename, w.bundle.id, CIRCUIT_BENCH_MODE, w.replay.seed,
                             w.replay.rules_id, fingerprint, w.settle, window.size(), w.peak, baseline, work.commands,
                             work.events, work.blocks, work.block_entities, work.entities, work.scheduled, work.draws,
                             final.overworld().random, final.overworld().random_tick, digest(final));
    if (measure) std::cout << timings(ns);
    std::cout << '\n';
}
} // namespace

int main(int argc, char** argv) try {
    if (argc != 5 || (std::string_view(argv[1]) != "--check" && std::string_view(argv[1]) != "--time"))
        throw std::invalid_argument("usage: engine_bench --check|--time java-1.21.4|java-1.21.8 workload.wl|file.ctrace ticks");
    const bool measure = std::string_view(argv[1]) == "--time";
    if (measure && std::string_view(CIRCUIT_BENCH_MODE) != "release")
        throw std::invalid_argument("timing requires a release build");
    const auto bundle = BundleRegistry::select_for_simulation(argv[2]);
    if (!bundle) throw std::invalid_argument("unknown simulation version");
    const std::filesystem::path path(argv[3]);
    const auto name = path.filename().string();
    if (name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-") != std::string::npos
        || (path.extension() != ".wl" && path.extension() != ".ctrace"))
        throw std::invalid_argument("expected a simple .wl or .ctrace filename");
    const std::string_view count(argv[4]);
    Tick ticks{};
    const auto end = count.data() + count.size();
    const auto parsed = std::from_chars(count.data(), end, ticks);
    if (parsed.ec != std::errc{} || parsed.ptr != end) throw std::invalid_argument("invalid tick count");

    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto size = file.tellg();
    if (size <= 0 || size > (8 << 20)) throw std::invalid_argument("expected a readable workload of 1 byte to 8 MiB");
    std::string source(static_cast<std::size_t>(size), '\0');
    if (!file.seekg(0).read(source.data(), size)) throw std::runtime_error("incomplete workload");
    const auto prepare = path.extension() == ".wl" ? bench::constructed : bench::recorded;
    run(prepare(**bundle, source, ticks), measure, name, storage::sha256_hex(std::as_bytes(std::span(source))));
    return 0;
} catch (const std::exception& error) {
    std::cerr << "engine_bench: " << error.what() << '\n';
    return 1;
}
