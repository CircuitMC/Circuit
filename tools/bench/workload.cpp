// SPDX-License-Identifier: AGPL-3.0-only
#include "workload.hpp"
#include <circuit/evidence/content.hpp>
#include <circuit/evidence/fixture_runner.hpp>
#include <algorithm>
#include <charconv>
#include <format>
#include <limits>
#include <map>
#include <sstream>
#include <stdexcept>

namespace circuit::bench {
namespace {
using namespace contracts;
using Batches = std::map<Tick, std::vector<Command>>;

void expect(bool ok, std::string_view message) {
    if (!ok) throw std::invalid_argument(std::string(message));
}

Workload empty_workload(const VersionBundle& bundle, Tick ticks) {
    expect(bundle.rules.has_value(), "bundle has no rules");
    expect(ticks && ticks <= max_ticks, "invalid window length");
    ReplayLog log{std::string(bundle.id), std::string(bundle.rules->id), 0, {}, std::string(bundle.rules->block_registry)};
    return {bundle, {}, {}, 0, std::move(log), 0};
}

constexpr std::size_t max_commands = 65'536;

void materialize(Workload& out, Batches& batches, Tick ticks) {
    const auto last = out.settle + ticks;
    expect(!batches.empty() && batches.begin()->first >= 1 && batches.rbegin()->first <= last,
           "command outside the run");
    std::uint64_t admission = 0;
    ReplayLimits limits;
    auto& log = out.replay;
    log.ticks.reserve(last);
    for (Tick t = 1; t <= last; ++t) {
        auto& batch = batches[t];
        expect(batch.size() <= (t <= out.settle ? max_setup_batch : limits.max_commands_per_tick),
               std::format("too many commands at tick {}", t));
        out.peak = std::max(out.peak, batch.size());
        // Input lines may alternate between ticks. Assign numbers only
        // once execution order, including all periodic actions, is fixed.
        for (auto& cmd : batch) cmd.admission = ++admission;
        log.ticks.push_back({t, std::move(batch)});
    }
    expect(admission <= max_commands, "too many commands");
    limits.max_commands_per_tick = std::max(limits.max_commands_per_tick, out.peak);
    const auto bytes = encode_replay(log, limits);
    expect(bytes.has_value(), "cannot encode workload");
    const auto decoded = decode_replay(*bytes, limits);
    expect(decoded && *decoded == log && check_replay_rules(*decoded, out.bundle), "workload replay differs");
}

class Line {
public:
    Line(const std::string& text, unsigned number) : in_(text), number_(number) {}
    void check(bool ok) const {
        if (!ok) throw std::invalid_argument(std::format("invalid workload at line {}", number_));
    }
    std::string word() {
        std::string value;
        check(static_cast<bool>(in_ >> value));
        return value;
    }
    template <class T> T read() {
        const auto token = word();
        T value{};
        const auto end = token.data() + token.size();
        const auto parsed = std::from_chars(token.data(), end, value);
        check(parsed.ec == std::errc{} && parsed.ptr == end);
        return value;
    }
    int integer(int lo, int hi) {
        const auto value = read<int>();
        check(value >= lo && value <= hi);
        return value;
    }
    bool more() { return !(in_ >> std::ws).eof(); }

private:
    std::istringstream in_;
    unsigned number_;
};

struct Periodic {
    Tick period;
    Tick phase;
    CommandBody action;
};

CommandBody action(Line& line, const evidence::ContentMapping& mapping, const VersionBundle& bundle) {
    const auto kind = line.word();
    const BlockPos pos{line.read<int>(), line.read<int>(), line.read<int>()};
    line.check(within_border(pos) && bundle.world.contains_y(pos.y));
    if (kind == "use") return UseBlock{pos};
    if (kind == "set") {
        const auto state = mapping.block(line.word());
        line.check(state.has_value());
        return SetBlock{pos, state->raw(), {}};
    }
    line.check(kind == "insert");
    const auto slot = static_cast<std::uint8_t>(line.integer(0, 255));
    const auto item = mapping.item(line.word());
    line.check(item.has_value());
    const auto count = static_cast<std::uint8_t>(line.integer(1, max_stack_size));
    return InsertItem{pos, slot, {*item, count}};
}
} // namespace

Workload constructed(const VersionBundle& bundle, std::string_view text, Tick ticks) {
    auto out = empty_workload(bundle, ticks);
    const auto* mapping = evidence::ContentMapping::for_game_version(bundle.schema.content_release);
    expect(mapping, "no content mapping");
    Batches batches;
    std::vector<Periodic> periodic;
    std::vector<SetGameRule> overrides;
    bool defaults = true;
    std::size_t commands = 0, columns = 0;
    const auto add = [&](Tick t, CommandBody body) {
        expect(++commands <= max_commands, "too many commands");
        batches[t].push_back({0, std::move(body)});
    };

    std::istringstream input{std::string(text)};
    unsigned number = 0;
    for (std::string row; std::getline(input, row);) {
        Line line(row, ++number);
        if (!line.more()) continue;
        const auto op = line.word();
        if (op.starts_with('#')) continue;
        if (op == "settle") {
            line.check(!out.settle);
            out.settle = line.integer(2, max_ticks);
        } else if (op == "ticket") {
            const auto id = static_cast<std::uint32_t>(line.integer(1, std::numeric_limits<int>::max()));
            const ChunkPos pos{line.read<int>(), line.read<int>()};
            const auto r = static_cast<std::uint8_t>(line.integer(0, bundle.limits.max_ticket_radius));
            const auto type = line.more() ? line.word() : "forced";
            line.check(type == "forced" || type == "player");
            const auto width = 2 * r + 5;
            columns += width * width;
            line.check(columns <= 40'000);
            if (type == "forced") {
                add(1, AddTicket{id, pos, r});
            } else {
                add(1, AddTicket{id, pos, r, TicketType::player_loading});
                const auto level = static_cast<std::uint8_t>(31 - std::min<int>(10, r));
                add(1, AddTicket{id + 1'000'000, pos, 0, TicketType::player_simulation, level});
            }
        } else if (op == "presence") {
            const auto id = line.integer(1, std::numeric_limits<int>::max());
            const Vec3 position{line.read<double>(), line.read<double>(), line.read<double>()};
            line.check(within_border(position) && bundle.world.contains_position_y(position.y));
            add(1, PlayerPresence{{static_cast<std::uint64_t>(id), 0}, position});
        } else if (op == "floor") {
            const auto y = line.read<int>();
            const auto state = mapping->block(line.more() ? line.word() : "minecraft:stone");
            line.check(!out.floor && bundle.world.contains_y(y) && state && !state->is_air()
                       && !gameplay::has_block_entity(state->type()));
            out.floor = Floor{y, *state};
        } else if (op == "rule") {
            SetGameRule rule{line.word(), line.read<int>()};
            line.check(gameplay::check_game_rule(bundle, rule).has_value());
            overrides.push_back(std::move(rule));
        } else if (op == "norules") {
            line.check(defaults);
            defaults = false;
        } else if (op == "at") {
            const auto tick = line.integer(0, 2 * max_ticks - 2);
            add(tick + 2, action(line, *mapping, bundle));
        } else if (op == "every") {
            const auto period = line.integer(1, 2 * max_ticks);
            const auto phase = line.integer(0, period - 1);
            periodic.push_back({static_cast<Tick>(period), static_cast<Tick>(phase), action(line, *mapping, bundle)});
        } else {
            line.check(false);
        }
        line.check(!line.more() && periodic.size() + overrides.size() <= max_commands);
    }
    expect(out.settle && columns, "expected settle and at least one ticket");
    expect(defaults || !out.floor, "floor requires random ticks disabled at tick 1");
    if (defaults)
        for (const auto name : {"randomTickSpeed", "doDaylightCycle", "doWeatherCycle"})
            add(1, SetGameRule{name, 0});
    for (auto& rule : overrides) add(2, std::move(rule));
    for (const auto& p : periodic) {
        Tick first = p.phase;
        while (first < 3) first += p.period;
        for (Tick t = first; t <= out.settle + ticks; t += p.period) add(t, p.action);
    }
    materialize(out, batches, ticks);
    return out;
}

Workload recorded(const VersionBundle& bundle, std::string_view text, Tick ticks) {
    auto out = empty_workload(bundle, ticks);
    auto fixture = evidence::parse_fixture(text);
    if (!fixture) throw std::invalid_argument(std::format("line {}: {}", fixture.error().line, fixture.error().message));
    expect(fixture->format == 1 && fixture->ticks <= max_ticks - 2 && !fixture->neighbor_update_limit,
           "expected a profiling fixture with the bundle's rule limits");
    // Resolve all block and item names against the selected release. This
    // reuses the actions only, without reinterpreting recorded observations.
    fixture->game_version = bundle.game_version;
    auto prepared = evidence::fixture_inputs(*fixture);
    if (!prepared) throw std::invalid_argument(prepared.error());
    expect(prepared->bundle.id == bundle.id, "fixture selected another bundle");
    out.options.level_random_seed = 0;
    out.options.sequence_seed = 0;
    out.settle = fixture->ticks + 2;
    materialize(out, prepared->by_tick, ticks);
    return out;
}

void check_tick(const runtime::Engine& engine, const TickInput& input) {
    const auto& trace = engine.trace();
    if (engine.time() != input.tick || std::ranges::any_of(trace, [](const auto& r) { return r.kind == TraceKind::command_rejected; })
        || std::ranges::count(trace, TraceKind::command_applied, &TraceRecord::kind) != std::ssize(input.commands))
        throw std::runtime_error(std::format("tick {} did not apply the full input", input.tick));
}

std::unique_ptr<runtime::Engine> prepare(const Workload& workload, const runtime::EngineFactory& factory) {
    const auto start = [&](const gameplay::WorldDump* state) {
        return factory(workload.bundle, workload.replay.seed, workload.options, state);
    };
    auto engine = start(nullptr);
    for (Tick i = 0; i < workload.settle; ++i) {
        const auto& input = workload.replay.ticks[i];
        engine->advance(input.commands);
        check_tick(*engine, input);
        if (i != 0 || !workload.floor) continue;

        // All tickets load on tick 1. No random ticks or block actions
        // run until tick 2. Seed terrain directly at this boundary, so it
        // never triggers placement rules or consumes command numbers.
        auto state = engine->dump();
        auto& level = state.level(DimensionId::overworld);
        expect(!level.chunks.empty() && level.blocks.empty(), "expected empty loaded columns");
        const auto [y, block] = *workload.floor;
        level.blocks.reserve(level.chunks.size() * 256);
        for (const auto& chunk : level.chunks) {
            const auto origin = chunk_origin(chunk.pos, y);
            for (int z = 0; z < 16; ++z)
                for (int x = 0; x < 16; ++x)
                    level.blocks.emplace_back(BlockPos{origin.x + x, y, origin.z + z}, block.raw());
        }
        gameplay::canonicalize(state);
        engine = start(&state);
    }
    return engine;
}

void Work::add(const Work& tick) {
    commands += tick.commands;
    events += tick.events;
    blocks += tick.blocks;
    block_entities += tick.block_entities;
    entities += tick.entities;
    scheduled += tick.scheduled;
    draws += tick.draws;
}

std::string Work::fields() const {
    return std::format("commands={} events={} blocks={} block_entities={} entities={} scheduled={} draws={}",
                       commands, events, blocks, block_entities, entities, scheduled, draws);
}

Work tick_work(const runtime::Engine& engine, const TickInput& input) {
    check_tick(engine, input);
    Work tick{input.commands.size(), engine.events().size(), engine.changes().blocks.size(),
              engine.changes().block_entities.size(), engine.changes().entities.size()};
    for (const auto& r : engine.trace()) {
        if (r.kind == TraceKind::tick_executed) ++tick.scheduled;
        if (r.kind == TraceKind::level_random_draw) tick.draws += r.a;
    }
    return tick;
}

} // namespace circuit::bench
