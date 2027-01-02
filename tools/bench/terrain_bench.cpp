// SPDX-License-Identifier: AGPL-3.0-only
// Generates the columns of an area as a level that gains a view does, in
// coordinate order and on one thread, and prints what it cost.
//
//   terrain_bench --version=1.21.8 --jar=server.jar --reports=generated/reports --seed=1
//       --dimension=overworld --at=0,0 [--side=17] [--revision=N] [--preset=NAME]
//       [--stages=1] [--samples=FILE] [--columns=1]
//
// The plain run takes the thread's CPU time and a digest of everything that a
// new column receives: blocks, biomes, scheduled turns, block entities,
// residents and structures. --stages adds the work of each stage: how often it
// ran, for how many columns, and its CPU time without that of inner stages.
// --samples notes call stacks by CPU time for samples.py.
#include "../../src/server/density_preset.hpp"
#include "../../src/server/generation_guard.hpp"
#include "../../src/server/server_data.hpp"
#include "resources.hpp"
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/generation_meter.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/structure_program.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/nbt.hpp>
#include <circuit/server/anvil.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <execinfo.h>
#include <format>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <sys/time.h>
#include <vector>

extern "C" const char __executable_start;

namespace {
using namespace circuit;
using namespace circuit::contracts;

double cpu_ms() noexcept {
    timespec now{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
    return static_cast<double>(now.tv_sec) * 1e3 + static_cast<double>(now.tv_nsec) * 1e-6;
}

struct Digest {
    std::uint64_t value = 14695981039346656037u;
    void add(std::uint64_t word) noexcept { value = (value ^ word) * 1099511628211u; }
    void bytes(std::span<const std::byte> data) noexcept {
        add(data.size());
        for (const auto b : data) add(std::to_integer<std::uint64_t>(b));
    }
    void text(std::string_view data) noexcept { bytes(std::as_bytes(std::span(data))); }
    void site(BlockPos p) noexcept {
        for (const int part : {p.x, p.y, p.z}) add(static_cast<std::uint32_t>(part));
    }
    void tag(const protocol::nbt::Tag& data) {
        protocol::Writer out;
        protocol::nbt::write_network(out, data);
        bytes(out.bytes());
    }
};

class Meter final : public gameplay::GenerationMeter {
public:
    struct Row {
        std::size_t runs{};
        std::set<std::pair<int, int>> columns;
        double self{}, total{};
    };
    void enter(std::string_view stage, const void* owner, ChunkPos pos) override {
        const auto now = cpu_ms();
        if (!open_.empty()) open_.back().row->self += now - open_.back().since;
        int known = 0;
        if (owner) known = owners_.try_emplace(owner, static_cast<int>(owners_.size()) + 1).first->second;
        auto& row = rows_[{std::string(stage), known}];
        ++row.runs;
        row.columns.emplace(pos.x, pos.z);
        const auto after = cpu_ms();
        open_.push_back({&row, after, after});
    }
    void leave() noexcept override {
        const auto now = cpu_ms();
        const auto& done = open_.back();
        done.row->self += now - done.since;
        done.row->total += now - done.start;
        open_.pop_back();
        if (!open_.empty()) open_.back().since = cpu_ms();
    }
    void print(double columns) const {
        std::cout << std::format("{:60} {:>9} {:>8} {:>6} {:>10} {:>10}\n", "stage", "runs", "columns", "times", "self ms/c", "total ms/c");
        std::vector<std::pair<std::pair<std::string, int>, const Row*>> order;
        for (const auto& [key, row] : rows_) order.emplace_back(key, &row);
        std::ranges::sort(order, std::ranges::greater{}, [](const auto& e) { return e.second->self; });
        for (const auto& [key, row] : order)
            std::cout << std::format("{:60} {:9} {:8} {:6.2f} {:10.4f} {:10.4f}\n", key.first + "#" + std::to_string(key.second), row->runs,
                row->columns.size(), static_cast<double>(row->runs) / static_cast<double>(row->columns.size()), row->self / columns, row->total / columns);
    }
private:
    struct Open { Row* row; double since, start; };
    std::map<std::pair<std::string, int>, Row> rows_;
    std::map<const void*, int> owners_;
    std::vector<Open> open_;
};

// Call stacks at every tick of the profiling timer.
constexpr int depth = 40;
std::vector<std::array<void*, depth>> stacks;
std::vector<int> lengths;
volatile std::sig_atomic_t taken;
void sample(int) {
    const auto at = static_cast<std::size_t>(taken);
    if (at >= stacks.size()) return;
    lengths[at] = backtrace(stacks[at].data(), depth);
    taken = static_cast<std::sig_atomic_t>(at + 1);
}

int run(std::map<std::string, std::string> args) {
    const auto text = [&](const std::string& name, std::string other) { return args.contains(name) ? args[name] : std::move(other); };
    const auto version = args["version"];
    const auto selected = BundleRegistry::select_for_replay("java-" + version, portal_rules);
    if (!selected) throw std::invalid_argument("unknown version " + version);
    const auto& bundle = **selected;
    const auto loaded = server::load_server_data(bundle, {args["jar"], {}, args["reports"]});
    if (!loaded) throw std::runtime_error("data packs: " + loaded.error());
    const auto seed = static_cast<std::uint64_t>(std::stoll(text("seed", "1")));
    const auto revision = args.contains("revision") ? static_cast<server::GeneratorRevision>(std::stoi(args["revision"])) : server::GeneratorRevision::latest;
    const auto began = cpu_ms();
    auto made = server::read_spatial_preset(bundle, *loaded->packs, text("preset", "minecraft:normal"), seed, true,
                                            gameplay::ClimateTies::column, true, revision);
    if (!made) throw std::runtime_error("refused: " + made.error());
    // As app/world.cpp wraps the terrain of a world that saves only its changes.
    const auto world = gameplay::Terrain::cache_columns(std::move(*made));
    const auto compiled = cpu_ms() - began;
    const auto level = dimension_by_name("minecraft:" + text("dimension", "overworld"));
    const auto* field = level ? world->select(*level) : nullptr;
    if (!field) throw std::runtime_error("the preset has no such dimension");
    int x0{}, z0{};
    if (std::sscanf(text("at", "0,0").c_str(), "%d,%d", &x0, &z0) != 2) throw std::invalid_argument("at");
    const int side = std::stoi(text("side", "17"));
    const auto shape = field->shape();
    const auto palette = field->palette();
    std::vector<std::uint64_t> raw;
    for (const auto state : palette) raw.push_back(state.raw());

    Meter meter;
    bench::Resources resources;
    std::map<ChunkPos, gameplay::ColumnStructures> starts;
    std::vector<double> times;
    Digest blocks, biomes, turns, boxes, bodies, structures;
    std::size_t turn_count{}, box_count{}, body_count{}, start_count{};
    if (args.contains("samples")) {
        stacks.resize(1u << 17);
        lengths.resize(stacks.size());
        std::array<void*, depth> warm;
        (void)backtrace(warm.data(), depth); // loads the unwinder outside the handler
        std::signal(SIGPROF, sample);
        const itimerval every{{0, 1000}, {0, 1000}};
        setitimer(ITIMER_PROF, &every, nullptr);
    }
    const auto start = cpu_ms();
    for (int x = x0; x < x0 + side; ++x) for (int z = z0; z < z0 + side; ++z) {
        const ChunkPos pos{x, z};
        const auto before = cpu_ms();
        if (args.contains("stages")) gameplay::GenerationMeter::active = &meter;
        std::optional<bench::Collect> collect;
        if (args.contains("stages")) collect.emplace(resources);
        std::expected<gameplay::StructureBirth, std::string> birth = gameplay::StructureBirth{};
        if (const auto& program = field->structures()) {
            const gameplay::GenerationMeter::Scope scope("structure starts and references", program.get(), pos);
            birth = program->column(pos, [&](ChunkPos p) -> std::optional<gameplay::ColumnStructures> {
                const auto found = starts.find(p);
                return found == starts.end() ? std::nullopt : std::optional(found->second);
            });
        }
        gameplay::Terrain::FluidUpdates pending;
        const auto cells = field->column(pos, &pending);
        const auto objects = field->initial_blocks(pos, cells);
        const auto residents = field->initial_entities(pos);
        const auto climate = field->biomes() ? field->biomes()->column(pos) : gameplay::BiomeField::Cells{};
        gameplay::GenerationMeter::active = nullptr;
        collect.reset();
        times.push_back(cpu_ms() - before);
        const auto sum = blocks.value;
        for (const auto cell : cells) blocks.add(raw[cell]);
        for (const auto cell : climate) biomes.add(cell);
        if (!birth) structures.text(birth.error());
        else {
            if (birth->index) {
                structures.bytes(birth->index.bytes());
                start_count += birth->index.starts().size();
                starts.insert_or_assign(pos, birth->index);
            }
            for (const auto& [at, state] : birth->writes) structures.site(at), structures.add(state.raw());
            for (const auto& [at, origin] : birth->origins)
                structures.site({at.x, 0, at.z}), structures.bytes(origin.bytes());
        }
        for (const auto& turn : pending) {
            turns.site(turn.pos);
            turns.add(turn.state.raw());
            turns.add((turn.delay ? *turn.delay + 1u : 0u) * 2u + turn.block);
            ++turn_count;
        }
        for (const auto& [at, box] : objects) {
            boxes.site(at);
            const auto state = palette[cells[static_cast<std::size_t>((at.y - shape.min_y) * 256 + (at.z & 15) * 16 + (at.x & 15))]];
            const auto saved = server::anvil::write_block_data(bundle, std::nullopt, state, box);
            if (saved) boxes.tag(*saved);
            else boxes.text(saved.error());
            if (box.loot) boxes.text(box.loot.id()), boxes.add(static_cast<std::uint64_t>(box.loot.seed));
            ++box_count;
        }
        for (const auto& body : residents) {
            for (const double part : {body.position.x, body.position.y, body.position.z}) bodies.add(std::bit_cast<std::uint64_t>(part));
            bodies.add(static_cast<std::uint64_t>(body.kind));
            const auto saved = server::anvil::write_entity(bundle, std::nullopt, *level, {&body});
            if (saved) bodies.tag(*saved);
            else bodies.text(saved.error());
            ++body_count;
        }
        if (args.contains("columns")) std::cout << std::format("column {} {} {:.3f} ms {:016x}\n", x, z, times.back(), blocks.value ^ sum);
    }
    const auto spent = cpu_ms() - start;
    if (args.contains("samples")) {
        const itimerval off{};
        setitimer(ITIMER_PROF, &off, nullptr);
        std::ofstream out(args["samples"]);
        for (std::size_t i = 0; i < static_cast<std::size_t>(taken); ++i) {
            for (int j = 2; j < lengths[i]; ++j)
                out << std::hex << static_cast<const char*>(stacks[i][static_cast<std::size_t>(j)]) - &__executable_start << ' ';
            out << '\n';
        }
    }
    const auto columns = static_cast<double>(times.size());
    double all{};
    for (const auto t : times) all += t;
    auto sorted = times;
    std::ranges::sort(sorted);
    const auto rank = [&](double part) { return sorted[static_cast<std::size_t>(part * (columns - 1))]; };
    std::cout << std::format("{} {} seed {} at {},{} side {} revision {}: {:.2f} ms per column, median {:.2f}, p95 {:.2f}, worst {:.2f}, "
                             "total {:.0f} ms (preset {:.0f} ms, with digests {:.0f} ms), peak {} MiB\n",
                             version, text("dimension", "overworld"), seed, x0, z0, side, static_cast<int>(revision), all / columns, rank(.5), rank(.95),
                             sorted.back(), all, compiled, spent, bench::peak_rss_kib() / 1024);
    std::cout << std::format("digest blocks {:016x} biomes {:016x} turns {}:{:016x} objects {}:{:016x} residents {}:{:016x} structures {}:{:016x} left out {}\n",
                             blocks.value, biomes.value, turn_count, turns.value, box_count, boxes.value, body_count, bodies.value,
                             start_count, structures.value, server::parts_left_out());
    if (args.contains("stages")) {
        meter.print(columns);
        std::cout << std::format("allocations per column {:.0f}, {:.1f} MiB\n", static_cast<double>(resources.allocations) / columns,
                                 static_cast<double>(resources.allocated_bytes) / columns / (1 << 20));
    }
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    try {
        std::map<std::string, std::string> args;
        for (int i = 1; i < argc; ++i) {
            const std::string_view arg(argv[i]);
            const auto split = arg.find('=');
            if (!arg.starts_with("--") || split == arg.npos) throw std::invalid_argument("expected --name=value");
            args[std::string(arg.substr(2, split - 2))] = arg.substr(split + 1);
        }
        for (const auto* name : {"version", "jar", "reports"})
            if (!args.contains(name)) throw std::invalid_argument(std::string("missing --") + name);
        return run(std::move(args));
    } catch (const std::exception& error) {
        std::cerr << "terrain_bench: " << error.what() << '\n';
        return 1;
    }
}
