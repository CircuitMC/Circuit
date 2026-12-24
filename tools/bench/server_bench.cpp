// SPDX-License-Identifier: AGPL-3.0-only
// One simulation thread with its play sessions, without sockets: the engine
// of the live server under the current rules, the presentation, and an outbox
// that frames packets as the network side does and drops them. The order of
// a tick is that of app/serve.cpp.
//
//   server_bench --count|--time|--check INPUT VERSION [--ticks N] [--warmup N] [--view N]
//
// --count  exact counters per tick and a digest of the packets of every
//          client. The same input gives the same numbers on a busy machine.
// --time   wall and thread CPU time per tick, nothing counted or hashed.
// --check  every tick against the oracle. Use a small --view.
#include "../../src/view/recovery.hpp"
#include "../../src/view/sessions.hpp"
#include "../../tests/oracle/oracle_engine.hpp"
#include "resources.hpp"
#include "server_inputs.hpp"
#include <circuit/protocol/framing.hpp>
#include <circuit/runtime/strict.hpp>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <ctime>
#include <format>
#include <iostream>
#include <map>
#include <numeric>
#include <stdexcept>

namespace {
using namespace circuit;
using namespace circuit::contracts;
using bench::ServerInput;
constexpr std::int32_t compression_threshold = 256;

struct Peer final : net::Peer {
    Peer(net::ConnId id, std::int32_t protocol) : id_(id), protocol_(protocol) {}
    net::ConnId id() const override { return id_; }
    std::int32_t protocol() const override { return protocol_; }
    bool closed() const override { return false; }
    std::size_t queued_bytes() const override { return 0; }
    net::ConnId id_;
    std::int32_t protocol_;
};

struct Inbox final : net::Inbox {
    void push(net::ConnId from, auto payload) { events.push_back({++cutoff, from, std::move(payload)}); }
    net::InboundBatch take_batch() override { return {cutoff, std::exchange(events, {})}; }
    std::vector<net::InboundEvent> events;
    std::uint64_t cutoff{};
};

struct Outbox final : net::Outbox {
    struct Stream {
        std::uint64_t hash{0xcbf29ce484222325ULL};
        std::size_t frames{}, bytes{};
    };
    explicit Outbox(bool hashes) : hashes_(hashes) {}
    void send(net::ConnId to, std::span<const std::byte> packet) override { send(to, share(packet)); }
    void send(net::ConnId to, const net::Frame& frame) override {
        auto& s = streams[to];
        ++s.frames;
        s.bytes += frame->size();
        if (hashes_) for (const auto b : *frame) s.hash = (s.hash ^ std::to_integer<std::uint64_t>(b)) * 0x100000001b3ULL;
    }
    void send(std::span<const net::ConnId> to, const net::Frame& frame) override {
        for (const auto id : to) send(id, frame);
    }
    net::Frame share(std::span<const std::byte> packet) override {
        return std::make_shared<const net::Bytes>(protocol::encode_frame(packet, compression_threshold));
    }
    void kick(net::ConnId, std::string_view reason) override {
        throw std::runtime_error("a client was disconnected: " + std::string(reason));
    }
    void flush() override {}
    std::map<net::ConnId, Stream> streams;

private:
    bool hashes_;
};

// Counts the reads that copy a whole column.
struct Counted final : view::recovery::Reads {
    using Reads::Reads;
    std::optional<runtime::ColumnSnapshot> column(ChunkKey key) const override {
        ++columns;
        return Reads::column(key);
    }
    mutable std::size_t columns{};
};

struct Sample {
    std::int64_t advance_wall{}, publish_wall{}, advance_cpu{}, publish_cpu{};
};

std::int64_t now(clockid_t clock) {
    timespec t;
    if (clock_gettime(clock, &t)) throw std::runtime_error("clock unavailable");
    return t.tv_sec * 1'000'000'000LL + t.tv_nsec;
}

class Server {
public:
    Server(const VersionBundle& bundle, ServerInput& input, bool hashes, bool counts)
        : bundle_(bundle), input_(input), out(hashes), wire_(bundle.protocol),
          engine(runtime::server_engine_factory()(bundle, input.seed, input.options, &input.world)),
          sessions_(bundle, [&] {
              view::Sessions::Config config{static_cast<std::int32_t>(input.clients.size()), input.view, input.simulation, 128, 1000,
                                            [this](const net::Identity& who) { return start_.at(who.name); }, input.game_mode};
              config.keep_alive_timeout = std::chrono::hours(24);
              config.allow_flight = true;
              config.presentation_fault = [](std::string_view report) { throw std::runtime_error(std::string(report)); };
              return config;
          }(), queue_), counted_(*engine), counts_(counts) {
        sessions_.restore(engine->dump());
    }

    // The admitted commands of the tick, for a second engine.
    std::vector<Command> commands;

    // `turn` counts from the first measured tick and is negative before it.
    void prepare(int turn) {
        const auto early = input_.clients.size() - input_.late;
        if (!engine->time()) while (ids_.size() < early) join(ids_.size());
        if (!turn) while (ids_.size() < input_.clients.size()) join(ids_.size());
        for (auto& body : input_.commands(engine->time())) queue_.admit(std::move(body)).value();
        for (std::size_t i = 0; i < ids_.size(); ++i)
            if (const auto to = input_.move(i, turn)) {
                protocol::Writer writer;
                writer.varint(wire_.serverbound(protocol::State::play, "move_player_pos_rot"));
                inbox_.push(ids_[i], writer.f64(to->x).f64(to->y).f64(to->z).f32(90).f32(0).u8(0).take());
            }
    }
    void advance() {
        const auto clock = view::Sessions::Clock::time_point{} + std::chrono::milliseconds(50 * engine->time());
        sessions_.process(inbox_, out, world(), {}, clock);
        sessions_.prepare_tick(world());
        commands = queue_.drain();
        engine->advance(commands);
    }
    void publish() {
        sessions_.publish(world(), out);
        out.flush();
    }
    std::size_t take_columns() { return std::exchange(counted_.columns, 0); }

private:
    const runtime::Engine& world() const { return counts_ ? static_cast<const runtime::Engine&>(counted_) : *engine; }
    void join(std::size_t i) {
        const auto name = std::format("Player{}", i);
        start_[name] = input_.clients[i];
        const net::ConnId id{0, static_cast<std::uint32_t>(i + 1), 1};
        ids_.push_back(id);
        net::JoinRequest request;
        request.peer = std::make_shared<Peer>(id, bundle_.protocol);
        request.identity = {protocol::Uuid{1, i + 1}.text(), name, false, {}};
        request.locale = "en_us";
        request.view_distance = input_.view;
        request.skin_parts = 127;
        inbox_.push(id, std::move(request));
        protocol::Writer writer;
        writer.varint(wire_.serverbound(protocol::State::play, "accept_teleportation"));
        inbox_.push(id, writer.varint(1).take());
    }

    const VersionBundle& bundle_;
    ServerInput& input_;
    std::map<std::string, Vec3> start_;
    CommandQueue queue_;
    Inbox inbox_;
    std::vector<net::ConnId> ids_;

public:
    Outbox out;

private:
    server::Wire wire_;

public:
    std::unique_ptr<runtime::Engine> engine;

private:
    view::Sessions sessions_;
    Counted counted_;
    bool counts_;
};

std::string distribution(std::string_view name, std::vector<std::int64_t> ns) {
    std::string raw;
    for (const auto sample : ns) raw += (raw.empty() ? "" : ",") + std::to_string(sample);
    std::ranges::sort(ns);
    const auto percentile = [&](std::size_t p) { return static_cast<double>(ns[(ns.size() * p + 99) / 100 - 1]) / 1e6; };
    const auto total = static_cast<double>(std::accumulate(ns.begin(), ns.end(), std::int64_t{})) / 1e6;
    return std::format(" {0}_mean={1} {0}_p50={2} {0}_p99={3} {0}_max={4} {0}_ns={5}", name, total / static_cast<double>(ns.size()),
                       percentile(50), percentile(99), static_cast<double>(ns.back()) / 1e6, raw);
}

int number(std::string_view text) {
    int value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || value < 0) throw std::invalid_argument("invalid number");
    return value;
}
} // namespace

int main(int argc, char** argv) try {
    constexpr auto usage = "usage: server_bench --count|--time|--check INPUT VERSION [--ticks N] [--warmup N] [--view N]";
    if (argc < 4 || argc % 2) throw std::invalid_argument(usage);
    const std::string_view mode(argv[1]);
    const bool time = mode == "--time", count = mode == "--count", check = mode == "--check";
    if (!time && !count && !check) throw std::invalid_argument(usage);
    if (time && std::string_view(CIRCUIT_BENCH_MODE) != "release")
        throw std::invalid_argument("measurements require a release build");
    const auto bundle = BundleRegistry::select_for_replay(argv[3], portal_rules);
    if (!bundle) throw std::invalid_argument("unknown version");
    std::optional<int> ticks, warmup, distance;
    for (int i = 4; i < argc; i += 2) {
        const std::string_view option(argv[i]);
        (option == "--ticks" ? ticks : option == "--warmup" ? warmup : option == "--view" ? distance
         : throw std::invalid_argument(usage)) = number(argv[i + 1]);
    }
    auto input = bench::server_input(argv[2], **bundle, distance);
    const auto settle = warmup.value_or(input.warmup), window = ticks.value_or(input.ticks);
    if (!window) throw std::invalid_argument("no tick to measure");

    Server server(**bundle, input, count || check, count);
    std::unique_ptr<runtime::Engine> oracle;
    if (check) oracle = circuit::oracle::oracle_engine_factory()(**bundle, input.seed, input.options, &input.world);

    std::vector<Sample> samples;
    bench::Resources total;
    std::size_t columns = 0, chunks = 0, dirty = 0, candidates = 0;
    std::map<net::ConnId, Outbox::Stream> before;
    for (int n = 0; n < settle + window; ++n) {
        const bool measured = n >= settle;
        if (n == settle) before = server.out.streams;
        server.prepare(n - settle);
        if (time) {
            Sample s;
            const auto wall = now(CLOCK_MONOTONIC), cpu = now(CLOCK_THREAD_CPUTIME_ID);
            server.advance();
            const auto wall_mid = now(CLOCK_MONOTONIC), cpu_mid = now(CLOCK_THREAD_CPUTIME_ID);
            server.publish();
            const auto cpu_end = now(CLOCK_THREAD_CPUTIME_ID), wall_end = now(CLOCK_MONOTONIC);
            s = {wall_mid - wall, wall_end - wall_mid, cpu_mid - cpu, cpu_end - cpu_mid};
            if (measured) samples.push_back(s);
        } else if (count && measured) {
            server.take_columns();
            bench::Resources tick;
            {
                bench::Collect collect(tick);
                server.advance();
                server.publish();
            }
            const auto read = server.take_columns();
            const auto& engine = *server.engine;
            std::cout << std::format("TICK index={} allocations={} bytes={} columns_read={} chunk_changes={} dirty_columns={} light_candidates={}\n",
                                     n - settle, tick.allocations, tick.allocated_bytes, read, engine.changes().chunks.size(),
                                     engine.persistence().columns.size(), engine.light_candidates().size());
            total.allocations += tick.allocations;
            total.allocated_bytes += tick.allocated_bytes;
            columns += read;
            chunks += engine.changes().chunks.size();
            dirty += engine.persistence().columns.size();
            candidates += engine.light_candidates().size();
        } else {
            server.advance();
            server.publish();
        }
        for (const auto& record : server.engine->events())
            if (record.kind == TraceKind::command_rejected) throw std::runtime_error(std::format("the engine rejected admission {} with code {} at tick {}", record.a, record.b,
                                                     server.engine->time()));
        if (oracle) {
            oracle->advance(server.commands);
            const auto& a = *server.engine;
            const auto& b = *oracle;
            if (a.dump() != b.dump() || a.events() != b.events() || a.changes() != b.changes() ||
                a.persistence() != b.persistence() || a.light_candidates() != b.light_candidates())
                throw std::runtime_error(std::format("the oracle differs at tick {}", a.time()));
        }
    }

    const auto state = server.engine->dump();
    std::size_t loaded = 0, entities = 0, sections = 0;
    for (const auto& level : state.levels) {
        loaded += static_cast<std::size_t>(std::ranges::count_if(level.chunks, [](const auto& c) { return c.level != gameplay::ChunkLevel::unloaded; }));
        entities += level.entities.size();
    }
    if (const auto column = server.engine->column({DimensionId::overworld, chunk_of(block_of(input.clients.front()))}))
        sections = static_cast<std::size_t>(std::ranges::count_if(column->sections, [](const auto& s) { return bool(s); }));
    std::size_t frames = 0, bytes = 0;
    std::uint64_t packets = 0;
    for (const auto& [id, stream] : server.out.streams) {
        const auto& old = before[id];
        frames += stream.frames - old.frames;
        bytes += stream.bytes - old.bytes;
        packets = (packets ^ stream.hash) * 0x100000001b3ULL;
    }
    std::cout << std::format("{} input={} version={} mode={} view={} clients={} warmup={} ticks={} loaded={} sections={} entities={}"
                             " frames={} frame_bytes={} digest={:016x}",
                             time ? "TIME" : count ? "COUNT" : "CHECK", argv[2], argv[3], CIRCUIT_BENCH_MODE, input.view,
                             input.clients.size(), settle, window, loaded, sections, entities, frames, bytes, digest(state));
    if (!time) std::cout << std::format(" packets={:016x}", packets);
    if (count) {
        const auto per = [&](std::size_t n) { return static_cast<double>(n) / window; };
        std::cout << std::format(" allocations_per_tick={} bytes_per_tick={} columns_read_per_tick={} chunk_changes_per_tick={}"
                                 " dirty_columns_per_tick={} light_candidates_per_tick={}",
                                 per(total.allocations), per(total.allocated_bytes), per(columns), per(chunks), per(dirty), per(candidates));
    }
    if (time) {
        const auto pick = [&](auto value) {
            std::vector<std::int64_t> ns;
            for (const auto& s : samples) ns.push_back(value(s));
            return ns;
        };
        std::cout << distribution("cpu", pick([](const Sample& s) { return s.advance_cpu + s.publish_cpu; }))
                  << distribution("wall", pick([](const Sample& s) { return s.advance_wall + s.publish_wall; }))
                  << distribution("advance_cpu", pick([](const Sample& s) { return s.advance_cpu; }))
                  << distribution("publish_cpu", pick([](const Sample& s) { return s.publish_cpu; }));
    }
    std::cout << '\n';
    return 0;
} catch (const std::exception& error) {
    std::cerr << argv[0] << ": " << error.what() << '\n';
    return 1;
}
