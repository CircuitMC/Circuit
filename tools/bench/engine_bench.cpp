// SPDX-License-Identifier: AGPL-3.0-only
#include "workload.hpp"
#ifdef CIRCUIT_BENCH_RESOURCES
#include "resources.hpp"
#endif
#include "../../tests/oracle/oracle_engine.hpp"
#include <circuit/runtime/strict.hpp>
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

enum class Mode { check, time, work, resources };

#ifndef CIRCUIT_BENCH_RESOURCES
void compare(const runtime::Engine& live, const runtime::Engine& restored, std::string_view source) {
    const auto a = live.dump(), b = restored.dump();
    if (live.time() != restored.time() || a != b || digest(a) != digest(b) || live.trace() != restored.trace()
        || live.events() != restored.events() || live.changes() != restored.changes()
        || live.persistence() != restored.persistence())
        throw std::runtime_error(std::format("{} differs at tick {}", source, live.time()));
}
#endif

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

void run(const bench::Workload& w, Mode mode, const std::string& filename, const std::string& fingerprint, bool strict) {
    const bool measure = mode == Mode::time;
    const bool check = mode == Mode::check || mode == Mode::work;
    const auto factory = strict ? runtime::strict_engine_factory() : oracle::oracle_engine_factory();
    auto engine = bench::prepare(w, factory);
    std::unique_ptr<runtime::Engine> restart;
#ifndef CIRCUIT_BENCH_RESOURCES
    std::unique_ptr<runtime::Engine> reference;
    if (strict && check) {
        reference = bench::prepare(w, oracle::oracle_engine_factory());
        compare(*engine, *reference, "oracle after setup");
    }
#endif
    std::string baseline;
    {
        const auto state = engine->dump();
        const auto& level = state.overworld();
        const auto loaded = std::ranges::count_if(level.chunks, [](const auto& c) { return c.level != ChunkLevel::unloaded; });
        baseline = std::format("start={:016x} loaded={} tickets={} presences={} initial_blocks={} random={} random_tick={}",
                               digest(state), loaded, state.tickets.size(), level.presences.size(),
                               level.blocks.size(), level.random, level.random_tick);
        if (check) {
            restart = factory(w.bundle, w.replay.seed, w.options, &state);
            const auto read = restart->dump();
            if (read != state || digest(read) != digest(state)) throw std::runtime_error("restart lost initial state");
        }
    }

    bench::Work work;
    const auto window = std::span(w.replay.ticks).subspan(w.settle);
    std::vector<std::int64_t> ns;
    if (measure) ns.reserve(window.size());
    for (const auto& input : window) {
#ifdef CIRCUIT_BENCH_RESOURCES
        bench::Resources resources;
        {
            bench::Collect collect(resources);
            engine->advance(input.commands);
        }
#else
        if (measure) {
            const auto before = Clock::now();
            engine->advance(input.commands);
            const auto elapsed = Clock::now() - before;
            ns.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count());
        } else {
            engine->advance(input.commands);
            restart->advance(input.commands);
            compare(*engine, *restart, "restart");
            if (reference) {
                reference->advance(input.commands);
                compare(*engine, *reference, "oracle");
            }
        }
#endif
        const auto tick = bench::tick_work(*engine, input);
        work.add(tick);
        if (mode == Mode::work || mode == Mode::resources) {
            std::cout << std::format("TICK index={} {}", engine->time() - w.settle, tick.fields());
#ifdef CIRCUIT_BENCH_RESOURCES
            std::cout << std::format(" {}={} writes={} random_columns={} requested_columns={} allocations={} allocated_bytes={}",
                                     strict ? "section_lookups" : "reads",
                                     resources.reads, resources.writes, resources.random_columns, resources.columns.size(),
                                     resources.allocations, resources.allocated_bytes);
            if (strict) std::cout << " storage_columns=" << resources.storage.size();
#endif
            std::cout << '\n';
        }
    }

    const auto final = engine->dump();
#ifdef CIRCUIT_BENCH_RESOURCES
    const auto rss = bench::peak_rss_kib();
#endif
    std::cout << std::format("{} wl={} version={} engine={} mode={} workers=1 trace=full seed={} rules={} packs=none input={}"
                             " settle={} ticks={} peak={} {} {} end_random={} end_random_tick={} digest={:016x}",
                             measure ? "RUN" : check ? "CHECK" : "RESOURCE", filename, w.bundle.id, strict ? "strict" : "oracle",
                             CIRCUIT_BENCH_MODE,
                             w.replay.seed, w.replay.rules_id, fingerprint, w.settle, window.size(), w.peak, baseline, work.fields(),
                             final.overworld().random, final.overworld().random_tick, digest(final));
    if (measure) std::cout << timings(ns);
#ifdef CIRCUIT_BENCH_RESOURCES
    std::cout << " peak_rss_kib=" << rss;
#endif
    std::cout << '\n';
}
} // namespace

int main(int argc, char** argv) try {
    const bool strict = argc == 6 && std::string_view(argv[5]) == "--strict";
    const std::string_view option = argc == 5 || strict ? argv[1] : "";
#ifdef CIRCUIT_BENCH_RESOURCES
    if (option != "--collect")
        throw std::invalid_argument("usage: engine_resources --collect version workload ticks [--strict]");
    constexpr Mode mode = Mode::resources;
#else
    if (option != "--check" && option != "--time" && option != "--work")
        throw std::invalid_argument("usage: engine_bench --check|--time|--work version workload ticks [--strict]");
    const auto mode = option == "--time" ? Mode::time : option == "--work" ? Mode::work : Mode::check;
#endif
    if ((mode == Mode::time || mode == Mode::resources) && std::string_view(CIRCUIT_BENCH_MODE) != "release")
        throw std::invalid_argument("measurements require a release build");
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
    run(prepare(**bundle, source, ticks), mode, name, storage::sha256_hex(std::as_bytes(std::span(source))), strict);
    return 0;
} catch (const std::exception& error) {
    std::cerr << argv[0] << ": " << error.what() << '\n';
    return 1;
}
