// SPDX-License-Identifier: AGPL-3.0-only
// Anvil import and export: round trips of every scenario's state, the
// unsupported-content policies, malformed input, and the world tools.
//
// Set CIRCUIT_ANVIL_EXPORT_DIR to keep the exported scenario and random
// sequence worlds, for loading them in the game.
#include "../support/scenarios.hpp"
#include "../support/check.hpp"
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/spawner.hpp>
#include <circuit/gameplay/rng.hpp>
#include <circuit/protocol/framing.hpp>
#include <circuit/protocol/nbt.hpp>
#include "../support/engine_run.hpp"
#include <circuit/server/anvil.hpp>
#include <algorithm>
#include <span>
#include <cstdlib>
#include <cstring>
#include <set>
#include <filesystem>
#include <optional>
#include <numeric>
#include <functional>
#include <initializer_list>
#include <limits>
#include <format>
#include <circuit/gameplay/block_registry.hpp>
#include <fstream>
#include <unistd.h>
#include <zlib.h>

using namespace circuit::test;
namespace anvil = circuit::server::anvil;
namespace nbt = circuit::protocol::nbt;
namespace fs = std::filesystem;
using circuit::test::make_engine;
using circuit::test::restore_engine;
using nbt::Tag;
using nbt::TagType;

namespace {
const VersionBundle& bundle() { return **BundleRegistry::select_for_simulation("java-1.21.8"); }

fs::path temporary_directory() {
    std::string templ = (fs::temp_directory_path() / "circuit-anvil-XXXXXX").string();
    require(::mkdtemp(templ.data()) != nullptr, "temporary directory");
    return templ;
}

// ---- an independent minimal Anvil writer for hand-made worlds ---------------

std::vector<std::byte> named(const Tag& root) {
    circuit::protocol::Writer w;
    nbt::write_named(w, "", root);
    return w.take();
}
std::vector<std::byte> gzip_bytes(std::span<const std::byte> in) {
    z_stream z{};
    deflateInit2(&z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 31, 8, Z_DEFAULT_STRATEGY);
    std::vector<std::byte> out(deflateBound(&z, static_cast<uLong>(in.size())) + 32);
    z.next_in = reinterpret_cast<Bytef*>(const_cast<std::byte*>(in.data()));
    z.avail_in = static_cast<uInt>(in.size());
    z.next_out = reinterpret_cast<Bytef*>(out.data());
    z.avail_out = static_cast<uInt>(out.size());
    deflate(&z, Z_FINISH);
    out.resize(out.size() - z.avail_out);
    deflateEnd(&z);
    return out;
}
void write(const fs::path& p, std::span<const std::byte> data) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}
std::vector<std::byte> gunzip_bytes(std::span<const std::byte> in) {
    z_stream z{};
    inflateInit2(&z, 31);
    std::vector<std::byte> out(1 << 20);
    z.next_in = reinterpret_cast<Bytef*>(const_cast<std::byte*>(in.data()));
    z.avail_in = static_cast<uInt>(in.size());
    z.next_out = reinterpret_cast<Bytef*>(out.data());
    z.avail_out = static_cast<uInt>(out.size());
    require(inflate(&z, Z_FINISH) == Z_STREAM_END, "gzip stream");
    out.resize(out.size() - z.avail_out);
    inflateEnd(&z);
    return out;
}
std::vector<std::byte> read(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::vector<char> c((std::istreambuf_iterator<char>(in)), {});
    std::vector<std::byte> out(c.size());
    std::memcpy(out.data(), c.data(), c.size());
    return out;
}
// One region file holding `chunks`, each with compression type `type`.
std::vector<std::byte> region(const std::vector<std::pair<ChunkPos, Tag>>& chunks, std::uint8_t type = 2) {
    std::vector<std::byte> out(8192);
    for (const auto& [pos, root] : chunks) {
        const auto raw = named(root);
        const auto body = type == 2 ? circuit::protocol::deflate_bytes(raw) : type == 1 ? gzip_bytes(raw) : raw;
        const auto start = out.size();
        const auto length = static_cast<std::uint32_t>(body.size() + 1);
        for (int i = 3; i >= 0; --i) out.push_back(static_cast<std::byte>((length >> (8 * i)) & 0xFF));
        out.push_back(static_cast<std::byte>(type));
        out.insert(out.end(), body.begin(), body.end());
        out.resize((out.size() + 4095) / 4096 * 4096);
        const auto k = static_cast<std::size_t>((pos.x & 31) + (pos.z & 31) * 32);
        const auto loc = static_cast<std::uint32_t>(((start / 4096) << 8) | ((out.size() - start) / 4096));
        for (int i = 0; i < 4; ++i) out[4 * k + static_cast<std::size_t>(i)] = static_cast<std::byte>((loc >> (24 - 8 * i)) & 0xFF);
    }
    return out;
}
Tag level_dat(std::int32_t data_version = anvil::supported_data_version, std::int64_t time = 100) {
    auto data = Tag::compound();
    data.set("DataVersion", Tag::int_(data_version));
    data.set("LevelName", Tag::string("hand made"));
    data.set("Time", Tag::long_(time));
    data.set("SpawnX", Tag::int_(1));
    data.set("SpawnY", Tag::int_(-60));
    data.set("SpawnZ", Tag::int_(2));
    auto gen = Tag::compound();
    gen.set("seed", Tag::long_(42));
    data.set("WorldGenSettings", std::move(gen));
    auto root = Tag::compound();
    root.set("Data", std::move(data));
    return root;
}
Tag sequence_entry(Tag source) {
    auto entry = Tag::compound();
    entry.set("source", std::move(source));
    return entry;
}
Tag sequence_file(std::int32_t version, Tag data) {
    auto root = Tag::compound();
    root.set("DataVersion", Tag::int_(version));
    root.set("data", std::move(data));
    return root;
}
Tag forced_ticket(ChunkPos pos) {
    auto ticket = Tag::compound();
    ticket.set("chunk_pos", Tag::int_array({pos.x, pos.z}));
    ticket.set("level", Tag::int_(31));
    ticket.set("type", Tag::string("minecraft:forced"));
    return ticket;
}

Tag ticket_list(std::initializer_list<Tag> tickets) {
    auto list = Tag::list(TagType::compound);
    for (const auto& entry : tickets) list.push(entry);
    return list;
}

Tag chunks_dat(std::int32_t version, Tag entries) {
    auto data = Tag::compound();
    if (entries.type() != TagType::end) data.set(version == 4189 ? "Forced" : "tickets", std::move(entries));
    auto root = Tag::compound();
    root.set("data", std::move(data));
    root.set("DataVersion", Tag::int_(version));
    return root;
}

// Three columns saved by both official servers after /forceload add.
// Keep the signed 1.21.4 Long values independent of the packing code.
Tag saved_forced_chunks(std::int32_t version, bool reverse = false) {
    if (version == 4189) {
        std::vector<std::int64_t> values{141733920736, -279172874177, -279172874176};
        if (reverse) std::ranges::reverse(values);
        return chunks_dat(version, Tag::long_array(std::move(values)));
    }
    std::vector<ChunkPos> positions{{-32, 32}, {63, -65}, {64, -65}};
    if (reverse) std::ranges::reverse(positions);
    auto list = Tag::list(TagType::compound);
    for (const auto pos : positions) list.push(forced_ticket(pos));
    return chunks_dat(version, std::move(list));
}

Tag block(std::string name, std::vector<std::pair<std::string, std::string>> props = {}) {
    auto t = Tag::compound();
    t.set("Name", Tag::string(std::move(name)));
    if (!props.empty()) {
        auto p = Tag::compound();
        for (auto& [k, v] : props) p.set(k, Tag::string(v));
        t.set("Properties", std::move(p));
    }
    return t;
}
// A full chunk whose section 0 (y 0-15) holds `palette`, cell i taking
// palette[i % palette.size()] in the first `cells` cells and palette[0] after.
Tag chunk(ChunkPos pos, std::vector<Tag> palette, std::size_t cells = 4) {
    auto root = Tag::compound();
    root.set("DataVersion", Tag::int_(anvil::supported_data_version));
    root.set("xPos", Tag::int_(pos.x));
    root.set("zPos", Tag::int_(pos.z));
    root.set("yPos", Tag::int_(-4));
    root.set("Status", Tag::string("minecraft:full"));
    auto sections = Tag::list(TagType::compound);
    auto s = Tag::compound();
    s.set("Y", Tag::byte(0));
    auto states = Tag::compound();
    const auto n = palette.size();
    auto list = Tag::list(TagType::compound);
    for (auto& p : palette) list.push(std::move(p));
    states.set("palette", std::move(list));
    if (n > 1) {
        const unsigned bits = std::max(4u, static_cast<unsigned>(std::bit_width(n - 1)));
        const unsigned per = 64 / bits;
        std::vector<std::int64_t> data((4096 + per - 1) / per);
        for (std::size_t i = 0; i < cells; ++i)
            data[i / per] |= static_cast<std::int64_t>(static_cast<std::uint64_t>(i % n) << ((i % per) * bits));
        states.set("data", Tag::long_array(std::move(data)));
    }
    s.set("block_states", std::move(states));
    sections.push(std::move(s));
    root.set("sections", std::move(sections));
    return root;
}
fs::path hand_made_world(const fs::path& dir, std::vector<std::pair<ChunkPos, Tag>> chunks, Tag level = level_dat()) {
    write(dir / "level.dat", gzip_bytes(named(level)));
    write(dir / "region" / "r.0.0.mca", region(chunks));
    return dir;
}

Tag double_list(double x, double y, double z) {
    auto v = Tag::list(TagType::double_);
    for (auto n : {x, y, z}) v.push(Tag::double_(n));
    return v;
}
Tag stone_drop(double x) {
    auto drop = Tag::compound(), stack = Tag::compound();
    stack.set("id", Tag::string("minecraft:stone"));
    stack.set("count", Tag::int_(1));
    drop.set("Item", std::move(stack));
    drop.set("id", Tag::string("minecraft:item"));
    drop.set("UUID", Tag::int_array({0, 0, 0, 7}));
    drop.set("Age", Tag::short_(0));
    drop.set("Pos", double_list(x, 67, 1.5));
    drop.set("Motion", double_list(0.2, 0, 0));
    return drop;
}
void write_drop(const fs::path& path, const VersionBundle& bundle, const Tag& drop,
                ChunkPos pos, ChunkPos slot, bool duplicate = false) {
    auto tag = Tag::compound(), items = Tag::list(TagType::compound);
    items.push(drop);
    if (duplicate) items.push(drop);
    tag.set("Entities", std::move(items));
    tag.set("Position", Tag::int_array({pos.x, pos.z}));
    tag.set("DataVersion", Tag::int_(bundle.data_version));
    write(path, region({{slot, std::move(tag)}}));
}
Tag angles(std::initializer_list<float> values) {
    auto list = Tag::list(TagType::float_);
    for (auto v : values) list.push(Tag::float_(v));
    return list;
}

// ---- comparisons ---------------------------------------------------------------

// What an export followed by an import keeps of a state: the import makes every
// column unloaded and renumbers creation orders, entity ids and tick suborders.
// A hopper's last tick only matters within a tick and is not saved.
struct Kept {
    Tick time{};
    std::int64_t day_time{};
    std::uint8_t difficulty{};
    std::map<std::string, std::int32_t> game_rules;
    std::tuple<std::int32_t, std::int32_t, std::int32_t, bool, bool> weather; // timers and flags; levels are not saved
    std::vector<ChunkPos> chunks;
    std::vector<std::pair<BlockPos, std::uint32_t>> blocks;
    std::vector<std::pair<BlockPos, BlockEntity>> block_entities;
    std::multiset<std::tuple<int, BlockPos, int, Tick, int>> ticks;
    std::multiset<std::tuple<Vec3, Vec3, std::uint16_t, int, std::uint32_t, bool, int, std::uint32_t, std::uint32_t, std::int32_t, std::int32_t>> entities;
    std::vector<std::pair<std::string, circuit::gameplay::RandomSequence>> sequences;
    circuit::gameplay::SequenceSettings sequence_settings;
    bool operator==(const Kept&) const = default;
};
Kept kept(const WorldDump& world) {
    const auto& d = world.overworld();
    const auto& w = world.weather;
    Kept k{world.time, world.day_time, world.difficulty, world.game_rules, {w.clear_time, w.rain_time, w.thunder_time, w.raining, w.thundering},
           {}, d.blocks, d.block_entities, {}, {}, d.sequences, world.sequence_settings};
    for (const auto& c : d.chunks) k.chunks.push_back(c.pos);
    for (auto& [pos, be] : k.block_entities) {
        be.order = 0;
        be.ticked = 0;
    }
    for (const auto& t : d.ticks) {
        // A block tick of a block without rules of its own whose block is
        // gone (fire that went out) is not saved: it names no block.
        if (t.list == circuit::contracts::TickList::block && t.tick.block == BlockType::other
            && !state_at(world, t.tick.pos).is(BlockType::other))
            continue;
        k.ticks.insert({static_cast<int>(t.list), t.tick.pos, static_cast<int>(t.tick.block), t.tick.due, t.tick.priority});
    }
    for (const auto& e : d.entities)
        k.entities.insert({e.position, e.velocity, e.fields().stack.item, e.fields().stack.count, static_cast<std::uint32_t>(std::min(e.fields().age, 6000)), e.on_ground,
                           static_cast<int>(e.kind), e.fields().carried.raw(), e.fields().fall_time, e.fields().fuse, e.fields().health});
    return k;
}
std::string describe(const Kept& a, const Kept& b) {
    if (a.time != b.time) return "time";
    if (a.day_time != b.day_time) return std::format("day time {} vs {}", a.day_time, b.day_time);
    if (a.difficulty != b.difficulty) return std::format("difficulty {} vs {}", a.difficulty, b.difficulty);
    if (a.game_rules != b.game_rules) return "game rules";
    if (a.weather != b.weather) return "weather";
    if (a.chunks != b.chunks) return std::format("chunks {} vs {}", a.chunks.size(), b.chunks.size());
    if (a.blocks != b.blocks) {
        for (std::size_t i = 0; i < std::min(a.blocks.size(), b.blocks.size()); ++i)
            if (a.blocks[i] != b.blocks[i])
                return std::format("block {} {} {}: {} vs {}", a.blocks[i].first.x, a.blocks[i].first.y, a.blocks[i].first.z,
                                   a.blocks[i].second, b.blocks[i].second);
        return std::format("block count {} vs {}", a.blocks.size(), b.blocks.size());
    }
    if (a.block_entities != b.block_entities) return "block entities";
    if (a.ticks != b.ticks) return std::format("ticks {} vs {}", a.ticks.size(), b.ticks.size());
    if (a.entities != b.entities) return std::format("entities {} vs {}", a.entities.size(), b.entities.size());
    if (a.sequences != b.sequences) return std::format("random sequences {} vs {}", a.sequences.size(), b.sequences.size());
    if (a.sequence_settings != b.sequence_settings) return "random sequence settings";
    return {};
}
} // namespace

namespace {
std::string losses_of(const anvil::ImportReport& report) {
    std::string out;
    for (const auto& loss : report.losses) out += "; " + anvil::loss_text(loss);
    return out;
}
} // namespace

int main() {
    Suite suite("anvil_tests");
    const auto root = temporary_directory();
    const char* keep = std::getenv("CIRCUIT_ANVIL_EXPORT_DIR");

    suite.run("placed block entities save what both official servers save", [&] {
        // tests/fixtures/collision/block-entities-*.txt: every block with a
        // block entity and the data it saves when just placed, as SNBT. The
        // registry gives each its type; default_block_entity its data.
        namespace registry = circuit::gameplay::registry;
        // SNBT as the target versions print it: keys in order, numbers with
        // their suffixes, strings in double quotes unless they hold one.
        std::function<std::string(const Tag&)> snbt = [&](const Tag& t) -> std::string {
            switch (t.type()) {
            case TagType::byte_: return std::format("{}b", t.integer());
            case TagType::short_: return std::format("{}s", t.integer());
            case TagType::int_: return std::format("{}", t.integer());
            case TagType::long_: return std::format("{}L", t.integer());
            case TagType::float_: return std::format("{:.1f}f", t.real());
            case TagType::double_: return std::format("{:.1f}d", t.real());
            case TagType::string: {
                const char q = t.text().find('"') != std::string::npos ? '\'' : '"';
                return q + t.text() + q;
            }
            case TagType::int_array: {
                std::string out = "[I;";
                for (std::size_t i = 0; i < t.array().size(); ++i) out += (i ? "," : "") + std::to_string(t.array()[i]);
                return out + "]";
            }
            case TagType::list: {
                std::string out = "[";
                for (std::size_t i = 0; i < t.items().size(); ++i) out += (i ? "," : "") + snbt(t.items()[i]);
                return out + "]";
            }
            case TagType::compound: {
                std::vector<std::size_t> order(t.keys().size());
                std::iota(order.begin(), order.end(), std::size_t{0});
                std::ranges::sort(order, [&](std::size_t a, std::size_t b) { return t.keys()[a] < t.keys()[b]; });
                std::string out = "{";
                for (std::size_t i = 0; i < order.size(); ++i) out += (i ? "," : "") + t.keys()[order[i]] + ":" + snbt(t.items()[order[i]]);
                return out + "}";
            }
            default: return "?";
            }
        };
        for (const auto release : {"1.21.8", "1.21.4"}) {
            std::ifstream in(fs::path(CIRCUIT_SOURCE_DIR) / "tests/fixtures/collision" / std::format("block-entities-{}.txt", release));
            std::set<std::uint32_t> with_entities;
            std::size_t blocks = 0;
            for (std::string line; std::getline(in, line);) {
                if (line.empty() || line.front() == '#') continue;
                const auto tab = line.find('\t');
                const auto name = line.substr(0, tab), saved = line.substr(tab + 1);
                const auto block = registry::find_block(release, name);
                require(block.has_value(), std::format("{} {}", release, name));
                with_entities.insert(*block);
                const auto type = registry::block_entity_type(registry::block(*block).default_state);
                if (saved == "none") {
                    // A moving piston's block entity exists only while it moves.
                    require(name == "minecraft:moving_piston" && type.empty(), name);
                    continue;
                }
                require(!type.empty(), std::format("{} {}: a type", release, name));
                const auto got = snbt(anvil::default_block_entity(registry::block(*block).default_state, release));
                require(got == saved, std::format("{} {}: official {}, Circuit {}", release, name, saved, got));
                ++blocks;
            }
            require(blocks > 160, std::format("{}: {} blocks", release, blocks));
            // Blocks the report does not list have none.
            for (std::uint32_t b = 0; b < registry::block_count(); ++b)
                if (!with_entities.contains(b) && registry::find_block(release, registry::game_name(b)) == b)
                    require(registry::block_entity_type(registry::block(b).default_state).empty(),
                            std::format("{} {}: no block entity", release, registry::game_name(b)));
        }
    });

    suite.run("scenario states round-trip through Anvil", [&] {
        std::size_t exported = 0, with_ticks = 0, with_entities = 0, with_moving = 0;
        for (const auto& s : all_scenarios()) {
            EngineRun run;
            const auto factory = run.factory();
            auto engine = factory(bundle(), s.seed, {}, nullptr);
            const auto previous = exported;
            Admissions admit;
            for (Tick t = 1; t <= s.ticks; ++t) {
                engine->advance(admit(s.inputs(t)));
                // Every regular sample of chunk_levels has pending block events,
                // which Anvil cannot store. Sample its built world before tick 3.
                if (t % std::max<Tick>(1, s.ticks / 4) != 0 && t != s.ticks && !(s.name == "chunk_levels" && t == 2)) continue;
                const auto state = engine->dump();
                if (!state.overworld().block_events.empty()) continue;
                const auto target = root / std::format("{}-{}", s.name, t);
                const auto report = anvil::export_world(state, bundle(), target, {.level_name = s.name, .seed = s.seed});
                require(report.has_value(), std::format("{} at {}: export: {}", s.name, t, report ? "" : report.error()));
                const auto back = anvil::import_world(target, bundle());
                require(back.has_value(), std::format("{} at {}: import: {}", s.name, t, back ? "" : back.error()));
                const auto diff = describe(kept(state), kept(back->state));
                require(diff.empty(), std::format("{} at {}: {}", s.name, t, diff));
                require(back->state.weather.rain_level == (state.weather.raining ? 1.0f : 0.0f)
                            && back->state.weather.thunder_level == (state.weather.thundering ? 1.0f : 0.0f),
                        "imported weather levels follow their flags");
                // The imported state is one the engine accepts and continues.
                auto resumed = factory(bundle(), s.seed, {}, &back->state);
                resumed->advance({});
                ++exported;
                with_ticks += state.overworld().ticks.empty() ? 0 : 1;
                with_entities += state.overworld().entities.empty() ? 0 : 1;
                with_moving += std::ranges::any_of(state.overworld().block_entities, [](const auto& b) { return b.second.kind == BlockType::moving_piston; });
                if (keep) fs::copy(target, fs::path(keep) / target.filename(), fs::copy_options::recursive | fs::copy_options::overwrite_existing);
            }
            require(exported > previous, s.name + ": no Anvil round trip");
            run.finish(s.name);
        }
        std::cout << std::format("  {} states exported and imported ({} with scheduled ticks, {} with item entities, {} with moving pistons)\n",
                                 exported, with_ticks, with_entities, with_moving);
        require(with_ticks > 0 && with_entities > 0 && with_moving > 0, "the states cover ticks, entities and moving pistons");
    });

    suite.run("falling blocks round-trip through Anvil", [&] {
        auto engine = make_engine(bundle(), 5);
        Admissions admit;
        engine->advance(admit({ticket(1, {0, 0}, 1)}));
        engine->advance(admit({place({3, -1, 3}, blocks::stone()), place({3, 6, 3}, registry_block("gravel"))}));
        for (int i = 0; i < 4; ++i) engine->advance({});
        const auto state = engine->dump();
        require(std::ranges::count_if(state.overworld().entities, [](const auto& e) { return e.kind == circuit::gameplay::EntityKind::falling_block; }) == 1,
                "gravel in the air");
        const auto target = root / "falling";
        require(anvil::export_world(state, bundle(), target, {.level_name = "falling", .seed = 5}).has_value(), "export");
        const auto back = anvil::import_world(target, bundle());
        require(back.has_value(), back ? "" : back.error());
        const auto diff = describe(kept(state), kept(back->state));
        require(diff.empty(), diff);
        // It falls on and lands after the import, once its chunk is loaded.
        auto resumed = restore_engine(bundle(), 5, back->state);
        Admissions again;
        resumed->advance(again({ticket(1, {0, 0}, 1)}));
        for (int i = 0; i < 20; ++i) resumed->advance({});
        require(state_at(resumed->dump(), {3, 0, 3}) == registry_block("gravel"), "landed");
        // How far it had fallen is saved (fall_distance) and read back.
        const auto fall = [](const WorldDump& w) {
            for (const auto& e : w.overworld().entities)
                if (e.kind == circuit::gameplay::EntityKind::falling_block) return e.fall_distance;
            return -1.0;
        };
        require(fall(state) > 0.0 && fall(back->state) == fall(state), "the fall distance");
    });

    suite.run("cacti waiting to break round-trip through Anvil with their ticks", [&] {
        // Two cacti, stone set beside the lower: it breaks in its block tick
        // (plant_supports), and the upper one waits for its own, a tick
        // later; that tick is saved and read back.
        auto engine = make_engine(bundle(), 5);
        Admissions admit;
        engine->advance(admit({ticket(1, {0, 0}, 1)}));
        const auto cactus = registry_block("cactus", {{"age", "0"}});
        engine->advance(admit({place({3, -1, 3}, registry_block("sand")), place({3, 0, 3}, cactus), place({3, 1, 3}, cactus)}));
        engine->advance(admit({place({4, 0, 3}, blocks::stone())}));
        const auto state = engine->dump();
        require(state_at(state, {3, 0, 3}).is_air() && state_at(state, {3, 1, 3}) == cactus
                    && std::ranges::any_of(state.overworld().ticks, [](const auto& t) { return t.tick.pos == BlockPos{3, 1, 3}; }),
                "the upper cactus's tick");
        const auto target = root / "cactus";
        require(anvil::export_world(state, bundle(), target, {.level_name = "cactus", .seed = 5}).has_value(), "export");
        const auto back = anvil::import_world(target, bundle());
        require(back.has_value() && back->report.unsupported.empty(), back ? "unsupported content" : back.error());
        const auto diff = describe(kept(state), kept(back->state));
        require(diff.empty(), diff);
        auto resumed = restore_engine(bundle(), 5, back->state);
        Admissions again;
        // Its tick runs once its chunk is loaded again.
        resumed->advance(again({ticket(1, {0, 0}, 1)}));
        for (int i = 0; i < 10; ++i) resumed->advance({});
        const auto after = resumed->dump();
        require(state_at(after, {3, 1, 3}).is_air() && after.overworld().ticks.empty(), "broken in its tick");
    });

    suite.run("buttons and torches round-trip through Anvil with their ticks", [&] {
        using circuit::gameplay::blocks::ButtonKind;
        auto engine = make_engine(bundle(), 5);
        Admissions admit;
        engine->advance(admit({ticket(1, {0, 0}, 1)}));
        engine->advance(admit({place({3, 0, 3}, blocks::stone()), place({4, 0, 3}, blocks::button(ButtonKind::stone, false, Direction::east)),
                              place({3, 0, 5}, blocks::stone()), place({4, 0, 5}, blocks::wall_torch(Direction::east)),
                              place({6, 0, 6}, blocks::torch()), place({2, 0, 5}, blocks::button(ButtonKind::warped, false, Direction::west))}));
        engine->advance(admit({circuit::contracts::UseBlock{{4, 0, 3}}, circuit::contracts::UseBlock{{2, 0, 5}}}));
        engine->advance({});
        const auto state = engine->dump();
        require(state.overworld().ticks.size() >= 2, "the pressed buttons wait for their release");
        const auto target = root / "buttons";
        require(anvil::export_world(state, bundle(), target, {.level_name = "buttons", .seed = 5}).has_value(), "export");
        const auto back = anvil::import_world(target, bundle());
        require(back.has_value(), back ? "" : back.error());
        const auto diff = describe(kept(state), kept(back->state));
        require(diff.empty(), diff);
        // Released on time after the import, once the chunk is loaded.
        auto resumed = restore_engine(bundle(), 5, back->state);
        Admissions again;
        resumed->advance(again({ticket(1, {0, 0}, 1)}));
        for (int i = 0; i < 40; ++i) resumed->advance({});
        const auto end = resumed->dump();
        require(!state_at(end, {4, 0, 3}).flag() && !state_at(end, {2, 0, 5}).flag(), "both released");
        require(state_at(end, {2, 0, 5}).variant() == static_cast<std::uint8_t>(ButtonKind::warped), "the warped button kept its kind");
        require(state_at(end, {4, 0, 5}) == blocks::wall_torch(Direction::east) && state_at(end, {6, 0, 6}) == blocks::torch(), "the torches");
    });

    suite.run("blocks with block entities that players place export their official defaults", [&] {
        // A bee nest and a jukebox placed on stone: each keeps an empty block
        // entity, written out as its type's defaults and read back as saved
        // data.
        namespace registry = circuit::gameplay::registry;
        auto engine = make_engine(bundle(), 5);
        Admissions admit;
        const circuit::contracts::PlayerKey alex{1, 2};
        engine->advance(admit({ticket(1, {0, 0}, 1)}));
        std::vector<CommandBody> commands;
        for (const auto& [x, item] : {std::pair{3, "minecraft:bee_nest"}, std::pair{5, "minecraft:jukebox"}}) {
            commands.push_back(place({x, 0, 3}, blocks::stone()));
            commands.push_back(circuit::contracts::SetPlayerSlot{alex, 36, {circuit::gameplay::items::by_name(item).value(), 1, 0}});
            commands.push_back(circuit::contracts::PlayerUse{alex, 36, {x, 0, 3}, Direction::up, Direction::north, Direction::north, false, false, 3, 3});
        }
        engine->advance(admit(std::move(commands)));
        const auto state = engine->dump();
        for (const int x : {3, 5}) {
            const auto* be = block_entity_at(state, {x, 1, 3});
            require(be && be->kind == BlockType::other && be->saved.bytes().empty(), std::format("an empty block entity at {}", x));
        }
        const auto target = root / "placed-entities";
        require(anvil::export_world(state, bundle(), target, {.level_name = "placed", .seed = 5}).has_value(), "export");
        const auto back = anvil::import_world(target, bundle());
        require(back.has_value(), back ? "" : back.error());
        for (const auto& [x, saved] : {std::pair{3, "bee_nest"}, std::pair{5, "jukebox"}}) {
            const auto* be = block_entity_at(back->state, {x, 1, 3});
            require(be && be->kind == BlockType::other, std::format("{}: imported", saved));
            circuit::protocol::Reader r(be->saved.bytes());
            const auto tag = nbt::read_network(r);
            const auto block = state_at(state, {x, 1, 3});
            require(tag && *tag == nbt::canonical(anvil::default_block_entity(block.registry_state(), "1.21.8")),
                    std::format("{}: the official defaults", saved));
        }
    });

    suite.run("furnaces round-trip through Anvil with their items and times", [&] {
        auto engine = make_engine(bundle(), 5);
        Admissions admit;
        engine->advance(admit({ticket(1, {0, 0}, 1)}));
        engine->advance(admit({place({2, 0, 2}, blocks::furnace(circuit::gameplay::blocks::FurnaceKind::smoker, Direction::east)),
                              insert({2, 0, 2}, 0, circuit::gameplay::items::by_name("minecraft:beef").value(), 3),
                              insert({2, 0, 2}, 1, circuit::gameplay::items::by_name("minecraft:coal").value(), 2)}));
        auto state = engine->dump();
        for (auto& level : state.levels)
            for (auto& [pos, be] : level.block_entities)
                if (be.kind == BlockType::furnace) {
                    be.lit_time = 700;
                    be.lit_total = 800;
                    be.cook_time = 42;
                    be.cook_total = 100;
                    be.recipes_used = {{"minecraft:cooked_beef_from_smoking", 4}};
                }
        const auto target = root / "furnace";
        require(anvil::export_world(state, bundle(), target, {.level_name = "furnace", .seed = 5}).has_value(), "export");
        const auto back = anvil::import_world(target, bundle());
        require(back.has_value(), back ? "" : back.error());
        require(state_at(back->state, {2, 0, 2}) == blocks::furnace(circuit::gameplay::blocks::FurnaceKind::smoker, Direction::east), "the smoker");
        const auto* be = block_entity_at(back->state, {2, 0, 2});
        require(be && be->kind == BlockType::furnace && be->slots.size() == 3 && be->slots[0].count == 3 && be->slots[1].count == 2,
                "its items");
        require(be->lit_time == 700 && be->lit_total == 800 && be->cook_time == 42 && be->cook_total == 100, "its times");
        require((be->recipes_used == std::vector<std::pair<std::string, std::int32_t>>{{"minecraft:cooked_beef_from_smoking", 4}}),
                "and the recipes it cooked");
    });

    suite.run("crafters round-trip through Anvil with their grid, disabled slots and crafting ticks", [&] {
        auto engine = make_engine(bundle(), 5);
        Admissions admit;
        engine->advance(admit({ticket(1, {0, 0}, 1)}));
        engine->advance(admit({place({2, 0, 2}, blocks::crafter(Direction::down, Direction::west, true, true)),
                              insert({2, 0, 2}, 4, circuit::gameplay::items::by_name("minecraft:oak_log").value(), 7)}));
        auto state = engine->dump();
        for (auto& level : state.levels)
            for (auto& [pos, be] : level.block_entities)
                if (be.kind == BlockType::crafter) {
                    be.disabled = 0b100000001;
                    be.crafting_ticks = 3;
                }
        const auto target = root / "crafter";
        require(anvil::export_world(state, bundle(), target, {.level_name = "crafter", .seed = 5}).has_value(), "export");
        const auto back = anvil::import_world(target, bundle());
        require(back.has_value(), back ? "" : back.error());
        require(state_at(back->state, {2, 0, 2}) == blocks::crafter(Direction::down, Direction::west, true, true), "the crafter");
        const auto* be = block_entity_at(back->state, {2, 0, 2});
        require(be && be->kind == BlockType::crafter && be->slots.size() == 9 && be->slots[4].count == 7, "its grid");
        require(be->disabled == 0b100000001 && be->crafting_ticks == 3, "its disabled slots and crafting ticks");
    });

    suite.run("brewing stands round-trip through Anvil with their slots, brew time and fuel", [&] {
        auto engine = make_engine(bundle(), 5);
        Admissions admit;
        engine->advance(admit({ticket(1, {0, 0}, 1)}));
        const auto wart = circuit::gameplay::items::by_name("minecraft:nether_wart").value();
        engine->advance(admit({place({2, 0, 2}, blocks::brewing_stand(0b010)), insert({2, 0, 2}, 1, circuit::gameplay::items::glass_bottle, 1),
                              insert({2, 0, 2}, 3, wart, 5)}));
        auto state = engine->dump();
        for (auto& level : state.levels)
            for (auto& [pos, be] : level.block_entities)
                if (be.kind == BlockType::brewing_stand) {
                    be.cook_time = 123;
                    be.cook_total = wart;
                    be.lit_time = 17;
                }
        const auto target = root / "brewing";
        require(anvil::export_world(state, bundle(), target, {.level_name = "brewing", .seed = 5}).has_value(), "export");
        const auto back = anvil::import_world(target, bundle());
        require(back.has_value(), back ? "" : back.error());
        require(state_at(back->state, {2, 0, 2}) == blocks::brewing_stand(0b010), "the stand with its bottle shown");
        const auto* be = block_entity_at(back->state, {2, 0, 2});
        require(be && be->kind == BlockType::brewing_stand && be->slots.size() == 5 && be->slots[1].item == circuit::gameplay::items::glass_bottle
                    && be->slots[3].count == 5,
                "its slots");
        require(be->cook_time == 123 && be->lit_time == 17 && be->cook_total == wart, "its brew time, fuel and the ingredient in its slot");
    });

    suite.run("lecterns round-trip through Anvil with their book and page", [&] {
        auto engine = make_engine(bundle(), 5);
        Admissions admit;
        engine->advance(admit({ticket(1, {0, 0}, 1)}));
        engine->advance(admit({place({2, 0, 2}, blocks::lectern(Direction::east, true)), place({4, 0, 2}, blocks::lectern(Direction::south))}));
        auto state = engine->dump();
        for (auto& level : state.levels)
            for (auto& [pos, be] : level.block_entities)
                if (be.kind == BlockType::lectern && pos == BlockPos{2, 0, 2}) {
                    be.slots = {named(circuit::gameplay::items::writable_book, 1, "Notes")};
                    be.cook_time = 2;
                }
        const auto target = root / "lectern";
        require(anvil::export_world(state, bundle(), target, {.level_name = "lectern", .seed = 5}).has_value(), "export");
        const auto back = anvil::import_world(target, bundle());
        require(back.has_value(), back ? "" : back.error());
        require(state_at(back->state, {2, 0, 2}) == blocks::lectern(Direction::east, true) && state_at(back->state, {4, 0, 2}) == blocks::lectern(Direction::south),
                "the lecterns, one with a book");
        const auto* be = block_entity_at(back->state, {2, 0, 2});
        require(be && be->kind == BlockType::lectern && be->slots.size() == 1 && be->slots[0] == named(circuit::gameplay::items::writable_book, 1, "Notes")
                    && be->cook_time == 2,
                "its book and page");
        const auto* empty = block_entity_at(back->state, {4, 0, 2});
        require(empty && empty->kind == BlockType::lectern && empty->slots.empty() && empty->cook_time == 0, "the other without");
    });

    suite.run("beacons round-trip through Anvil with their levels and powers", [&] {
        namespace fx = circuit::gameplay::effects;
        auto engine = make_engine(bundle(), 5);
        Admissions admit;
        engine->advance(admit({ticket(1, {0, 0}, 1)}));
        engine->advance(admit({place({2, 1, 2}, blocks::beacon()), place({5, 1, 2}, blocks::beacon())}));
        auto state = engine->dump();
        for (auto& level : state.levels)
            for (auto& [pos, be] : level.block_entities)
                if (be.kind == BlockType::beacon && pos == BlockPos{2, 1, 2}) {
                    be.levels = 3;
                    be.primary = static_cast<std::uint8_t>(*fx::id("speed") + 1);
                    be.secondary = static_cast<std::uint8_t>(*fx::id("regeneration") + 1);
                    be.beam = true;
                }
        const auto target = root / "beacon";
        require(anvil::export_world(state, bundle(), target, {.level_name = "beacon", .seed = 5}).has_value(), "export");
        const auto back = anvil::import_world(target, bundle());
        require(back.has_value(), back ? "" : back.error());
        const auto* be = block_entity_at(back->state, {2, 1, 2});
        require(state_at(back->state, {2, 1, 2}) == blocks::beacon() && be && be->kind == BlockType::beacon && be->levels == 3
                    && be->primary == *fx::id("speed") + 1 && be->secondary == *fx::id("regeneration") + 1 && !be->beam,
                "its levels and powers (its beam is found at its next cycle)");
        const auto* plain = block_entity_at(back->state, {5, 1, 2});
        require(plain && plain->kind == BlockType::beacon && plain->levels == 0 && plain->primary == 0 && plain->secondary == 0, "the other without");
    });

    suite.run("trapped chests round-trip through Anvil as trapped chests with their contents", [&] {
        auto engine = make_engine(bundle(), 5);
        Admissions admit;
        engine->advance(admit({ticket(1, {0, 0}, 1)}));
        engine->advance(admit({place({2, 0, 2}, blocks::chest(Direction::north, blocks::ChestType::left, true)),
                              place({3, 0, 2}, blocks::chest(Direction::north, blocks::ChestType::right, true)),
                              place({5, 0, 2}, blocks::chest(Direction::south))}));
        auto state = engine->dump();
        for (auto& level : state.levels)
            for (auto& [pos, be] : level.block_entities)
                if (pos == BlockPos{3, 0, 2}) be.slots[4] = {circuit::gameplay::items::stone, 9};
        const auto target = root / "trapped";
        require(anvil::export_world(state, bundle(), target, {.level_name = "trapped", .seed = 5}).has_value(), "export");
        const auto back = anvil::import_world(target, bundle());
        require(back.has_value(), back ? "" : back.error());
        require(state_at(back->state, {2, 0, 2}) == blocks::chest(Direction::north, blocks::ChestType::left, true)
                    && state_at(back->state, {3, 0, 2}) == blocks::chest(Direction::north, blocks::ChestType::right, true)
                    && state_at(back->state, {5, 0, 2}) == blocks::chest(Direction::south),
                "the trapped halves and the chest");
        const auto* be = block_entity_at(back->state, {3, 0, 2});
        require(be && be->kind == BlockType::chest && be->slots.size() == 27 && be->slots[4] == circuit::contracts::ItemStack{circuit::gameplay::items::stone, 9},
                "the trapped half's contents");
    });

    suite.run("barrels round-trip through Anvil with their contents", [&] {
        auto engine = make_engine(bundle(), 5);
        Admissions admit;
        engine->advance(admit({ticket(1, {0, 0}, 1)}));
        engine->advance(admit({place({2, 0, 2}, blocks::barrel(Direction::down)), place({4, 0, 2}, blocks::barrel(Direction::east, true))}));
        auto state = engine->dump();
        for (auto& level : state.levels)
            for (auto& [pos, be] : level.block_entities)
                if (pos == BlockPos{2, 0, 2}) be.slots[26] = {circuit::gameplay::items::oak_planks, 12};
        const auto target = root / "barrel";
        require(anvil::export_world(state, bundle(), target, {.level_name = "barrel", .seed = 5}).has_value(), "export");
        const auto back = anvil::import_world(target, bundle());
        require(back.has_value(), back ? "" : back.error());
        require(state_at(back->state, {2, 0, 2}) == blocks::barrel(Direction::down) && state_at(back->state, {4, 0, 2}) == blocks::barrel(Direction::east, true),
                "the barrels, one open");
        const auto* be = block_entity_at(back->state, {2, 0, 2});
        require(be && be->kind == BlockType::barrel && be->slots.size() == 27
                    && be->slots[26] == circuit::contracts::ItemStack{circuit::gameplay::items::oak_planks, 12},
                "its contents");
    });

    suite.run("shulker boxes round-trip through Anvil with their color and contents", [&] {
        auto engine = make_engine(bundle(), 5);
        Admissions admit;
        engine->advance(admit({ticket(1, {0, 0}, 1)}));
        engine->advance(admit({place({2, 0, 2}, blocks::shulker_box(Direction::east, 12))}));
        auto state = engine->dump();
        for (auto& level : state.levels)
            for (auto& [pos, be] : level.block_entities)
                if (pos == BlockPos{2, 0, 2}) be.slots[5] = {circuit::gameplay::items::iron_ingot, 7};
        const auto target = root / "shulker";
        require(anvil::export_world(state, bundle(), target, {.level_name = "shulker", .seed = 5}).has_value(), "export");
        const auto back = anvil::import_world(target, bundle());
        require(back.has_value(), back ? "" : back.error());
        const auto* be = block_entity_at(back->state, {2, 0, 2});
        require(state_at(back->state, {2, 0, 2}) == blocks::shulker_box(Direction::east, 12) && be && be->kind == BlockType::shulker_box
                    && be->slots.size() == 27 && be->slots[5] == circuit::contracts::ItemStack{circuit::gameplay::items::iron_ingot, 7},
                "the blue box and its iron");
    });

    suite.run("ender chests round-trip through Anvil", [&] {
        auto engine = make_engine(bundle(), 5);
        Admissions admit;
        engine->advance(admit({ticket(1, {0, 0}, 1)}));
        engine->advance(admit({place({2, 0, 2}, blocks::ender_chest(Direction::west))}));
        const auto state = engine->dump();
        const auto target = root / "ender";
        require(anvil::export_world(state, bundle(), target, {.level_name = "ender", .seed = 5}).has_value(), "export");
        const auto back = anvil::import_world(target, bundle());
        require(back.has_value(), back ? "" : back.error());
        const auto* be = block_entity_at(back->state, {2, 0, 2});
        require(state_at(back->state, {2, 0, 2}) == blocks::ender_chest(Direction::west) && be && be->kind == BlockType::ender_chest && be->slots.empty(),
                "the ender chest and its block entity");
    });

    suite.run("daylight detectors round-trip through Anvil with their block entities", [&] {
        auto engine = make_engine(bundle(), 5);
        Admissions admit;
        engine->advance(admit({ticket(1, {0, 0}, 1)}));
        engine->advance(admit({circuit::contracts::SetDayTime{6000}, circuit::contracts::SetDifficulty{3}, place({3, 0, 3}, blocks::daylight_detector()),
                              place({5, 0, 3}, blocks::daylight_detector(true))}));
        while (engine->dump().time % 20 != 0) engine->advance({});
        const auto state = engine->dump();
        require(state_at(state, {3, 0, 3}) == blocks::daylight_detector(false, 15) && state.difficulty == 3,
                "the detector saw the noon sky; the world is hard");
        const auto target = root / "daylight";
        require(anvil::export_world(state, bundle(), target, {.level_name = "daylight", .seed = 5}).has_value(), "export");
        const auto back = anvil::import_world(target, bundle());
        require(back.has_value(), back ? "" : back.error());
        const auto diff = describe(kept(state), kept(back->state));
        require(diff.empty(), diff);
        const auto& entities = back->state.overworld().block_entities;
        require(std::ranges::count_if(entities, [](const auto& e) { return e.second.kind == BlockType::daylight_detector; }) == 2,
                "both block entities");
        // The imported detectors keep ticking: at midnight the inverted one gives 11.
        auto resumed = restore_engine(bundle(), 5, back->state);
        Admissions again;
        resumed->advance(again({ticket(1, {0, 0}, 1), circuit::contracts::SetDayTime{18000}}));
        for (int i = 0; i < 20; ++i) resumed->advance({});
        const auto end = resumed->dump();
        require(state_at(end, {3, 0, 3}) == blocks::daylight_detector() && state_at(end, {5, 0, 3}) == blocks::daylight_detector(true, 11),
                "midnight after the import");
    });

    suite.run("dispensers and droppers round-trip through Anvil with their contents and pending ticks", [&] {
        auto engine = make_engine(bundle(), 5);
        Admissions admit;
        engine->advance(admit({ticket(1, {0, 0}, 1)}));
        engine->advance(admit({place({3, 0, 3}, blocks::dispenser(Direction::up)), place({5, 0, 3}, blocks::dispenser(Direction::north, true))}));
        engine->advance(admit({insert({3, 0, 3}, 4, items::stone, 7), insert({5, 0, 3}, 8, items::glass, 2)}));
        // Triggered, with the dispense tick pending at the export.
        engine->advance(admit({place({3, 0, 2}, blocks::redstone_block())}));
        const auto state = engine->dump();
        require(state_at(state, {3, 0, 3}) == blocks::dispenser(Direction::up, false, true), "triggered");
        const auto target = root / "dispensers";
        require(anvil::export_world(state, bundle(), target, {.level_name = "dispensers", .seed = 5}).has_value(), "export");
        const auto back = anvil::import_world(target, bundle());
        require(back.has_value(), back ? "" : back.error());
        const auto diff = describe(kept(state), kept(back->state));
        require(diff.empty(), diff);
        const auto* dropper = block_entity_at(back->state, {5, 0, 3});
        require(dropper && dropper->kind == BlockType::dispenser && dropper->slots.size() == 9 && dropper->slots[8] == ItemStack{items::glass, 2},
                "the dropper's slots");
        // The imported dispenser fires its pending tick.
        auto resumed = restore_engine(bundle(), 5, back->state);
        Admissions again;
        resumed->advance(again({ticket(1, {0, 0}, 1)}));
        // Its chunk ticks again once loaded; then the pending tick runs.
        for (int i = 0; i < 40; ++i) resumed->advance({});
        const auto end = resumed->dump();
        const auto* dispenser = block_entity_at(end, {3, 0, 3});
        require(dispenser && dispenser->slots[4] == ItemStack{items::stone, 6}, "one stone dispensed after the import");
    });

    const auto check_primed_tnt = [&](const VersionBundle& selected) {
        const auto tnt = registry::find_block(selected.schema.content_release, "tnt");
        require(tnt.has_value(), "TNT in the selected block registry");
        const auto block = BlockState::registered(registry::block(*tnt).default_state);
        auto engine = make_engine(selected, 5);
        Admissions admit;
        engine->advance(admit({ticket(1, {0, 0}, 1)}));
        engine->advance(admit({place({3, 0, 3}, block), place({4, 0, 3}, blocks::redstone_block())}));
        for (int i = 0; i < 10; ++i) engine->advance({});
        const auto state = engine->dump();
        const auto& primed = state.overworld().entities;
        // Primed in the tick of the placement, which counts too.
        require(primed.size() == 1 && primed.front().kind == EntityKind::primed_tnt && primed.front().tnt().fuse == 69,
                "one primed TNT, eleven ticks into its fuse");
        const auto target = root / std::format("tnt-{}", selected.game_version);
        const auto saved = anvil::export_world(state, selected, target, {.level_name = "tnt", .seed = 5});
        require(saved.has_value(), saved ? "" : saved.error());
        if (keep) fs::copy(target, fs::path(keep) / target.filename(), fs::copy_options::recursive | fs::copy_options::overwrite_existing);
        const auto back = anvil::import_world(target, selected);
        require(back.has_value(), back ? "" : back.error());
        const auto diff = describe(kept(state), kept(back->state));
        require(diff.empty(), diff);
        const auto fall = primed.front().fall_distance;
        const auto expected = selected.data_version == 4189 ? static_cast<float>(fall) : fall;
        require(fall > 0 && back->state.overworld().entities.front().fall_distance == expected,
                "the nonzero fall distance uses the selected format's precision");
        // Count the reload tick and the next tick before the fuse resumes.
        auto resumed = restore_engine(selected, 5, back->state);
        Admissions again;
        resumed->advance(again({ticket(1, {0, 0}, 1)}));
        for (int tick = 1; tick <= 70; ++tick) {
            const auto current = resumed->dump();
            const auto& entities = current.overworld().entities;
            const int remaining = 69 - std::max(0, tick - 2);
            require(entities.size() == 1 && entities.front().kind == EntityKind::primed_tnt &&
                    entities.front().tnt().fuse == remaining && of_kind(resumed->events(), TraceKind::explosion).empty(),
                    std::format("fuse {} at tick {} after reload", remaining, tick));
            resumed->advance({});
        }
        require(resumed->dump().overworld().entities.empty() && of_kind(resumed->events(), TraceKind::explosion).size() == 1,
                "one explosion removes the primed TNT at tick 71");
    };
    suite.run("primed TNT round-trips through Anvil with its fuse", [&] { check_primed_tnt(bundle()); });
    suite.run("primed TNT round-trips through Anvil with its fuse on 1.21.4", [&] {
        check_primed_tnt(**BundleRegistry::select_for_simulation("java-1.21.4"));
    });

    suite.run("arrows round-trip through Anvil", [&] {
        auto engine = make_engine(bundle(), 5);
        Admissions admit;
        engine->advance(admit({ticket(1, {0, 0}, 1)}));
        engine->advance(admit({place({8, 0, 3}, blocks::obsidian()), SummonEntity{"minecraft:arrow", {2.5, 0.5, 3.5}, {1.0, 0.05, 0.0}, 80, 100},
                              SummonEntity{"minecraft:arrow", {2.5, 5.5, 3.5}, {0.2, 0.3, 0.0}, 80, 0}}));
        for (int i = 0; i < 8; ++i) engine->advance({});
        const auto state = engine->dump();
        const auto stuck = std::ranges::count_if(state.overworld().entities, [](const auto& e) { return e.kind == circuit::gameplay::EntityKind::arrow && e.arrow().in_ground; });
        require(stuck == 1, "one arrow stuck, one in flight");
        const auto target = root / "arrows";
        require(anvil::export_world(state, bundle(), target, {.level_name = "arrows", .seed = 5}).has_value(), "export");
        const auto back = anvil::import_world(target, bundle());
        require(back.has_value(), back ? "" : back.error());
        const auto lost = [](const WorldDump& w) {
            std::vector<std::tuple<Vec3, Vec3, bool, std::int32_t, std::int32_t>> out;
            for (const auto& e : w.overworld().entities) out.emplace_back(e.position, e.velocity, e.fields().in_ground, e.fields().life, e.fields().fire);
            std::ranges::sort(out);
            return out;
        };
        require(lost(state) == lost(back->state), "arrows kept with their state");
    });

    suite.run("persistent entity UUIDs follow their source entry, independent of the new logical id", [&] {
        using circuit::entity::Uuid;
        constexpr Uuid ns{1, 2}, first{0xffffffff12345678ULL, 0x80000000aaaaaaaaULL}, second{0, 3};
        const auto dir = hand_made_world(root / "uuid-source", {{{0, 0}, chunk({}, {block("minecraft:air")})}});
        const auto source = [&](std::optional<Tag> other) {
            auto data = Tag::compound();
            data.set("DataVersion", Tag::int_(anvil::supported_data_version));
            data.set("Position", Tag::int_array({0, 0}));
            auto list = Tag::list(TagType::compound);
            for (int i = 0; i < 2; ++i) {
                auto entry = Tag::compound();
                entry.set("id", Tag::string("minecraft:snowball"));
                auto pos = Tag::list(TagType::double_);
                for (auto v : {3.5 + i, 12.0, 3.5}) pos.push(Tag::double_(v));
                entry.set("Pos", std::move(pos));
                if (i == 0) entry.set("UUID", Tag::int_array({-1, 0x12345678, INT32_MIN, -1431655766}));
                else if (other) entry.set("UUID", *other);
                list.push(std::move(entry));
            }
            data.set("Entities", std::move(list));
            write(dir / "entities" / "r.0.0.mca", region({{{0, 0}, std::move(data)}}));
        };
        const anvil::ImportOptions input{.entity_namespace = ns};
        const anvil::ExportOptions output{.expected_entity_namespace = ns};
        source(Tag::int_array({0, 0, 0, 3}));
        auto state = anvil::import_world(dir, bundle(), input).value().state;
        auto& entities = state.level(DimensionId::overworld).entities;
        require(state.entity_namespace == ns && entities.size() == 2 && entities[0].uuid == first && entities[1].uuid == second,
                "the high bit of each signed NBT integer survives");
        require(!anvil::import_world(dir, bundle(), {.entity_namespace = ns, .reserved_players = {{0, 3}}}),
                "reserved player collision");
        require(!anvil::import_world(dir, bundle(), {.entity_namespace = Uuid{}}), "zero namespace");
        require(!anvil::export_world(state, bundle(), root / "no-ns") &&
                !anvil::export_world(state, bundle(), root / "wrong-ns", {.expected_entity_namespace = Uuid{2, 1}}),
                "identity export must be explicit");
        // Return under fresh logical ids in the opposite order.
        std::ranges::reverse(entities);
        for (auto& e : entities) e.id = EntityId{state.next_entity_id++};
        for (auto kind : {EntityKind::item, EntityKind::falling_block, EntityKind::primed_tnt, EntityKind::arrow,
                          EntityKind::minecart, EntityKind::boat, EntityKind::experience_orb}) {
            auto& e = entities.emplace_back(kind);
            e.position = {1, 4, 2};
            e.id = EntityId{state.next_entity_id++};
            e.uuid = {7, e.id.value};
            if (kind == EntityKind::item) e.item().stack = {items::stone, 2};
            if (kind == EntityKind::falling_block) e.falling().carried = blocks::stone();
            if (kind == EntityKind::boat) e.boat().variant = 2;
        }
        const auto target = root / "uuid-result";
        require(anvil::export_world(state, bundle(), target, output).value().entities == entities.size(), "eight kinds exported");
        const auto restored = anvil::import_world(target, bundle(), input).value();
        const auto& back = restored.state.overworld().entities;
        require(back.size() == entities.size() && back[0].id != entities[0].id, "logical ids reassigned");
        for (std::size_t i = 0; i < back.size(); ++i)
            require(back[i].uuid == entities[i].uuid && back[i].position == entities[i].position && back[i].kind == entities[i].kind,
                    "UUID stays attached after reordering");
        entities[0].uuid = first;
        const auto bad = root / "duplicate-export";
        require(!anvil::export_world(state, bundle(), bad, output) && !fs::exists(bad), "invalid state produces no export");
        const auto refuse = [&](std::optional<Tag> other, std::string_view why) {
            source(std::move(other));
            const auto result = anvil::import_world(dir, bundle(), input);
            require(!result && result.error().contains("entry 1") && result.error().contains(why), "bad identity names its source");
        };
        refuse(std::nullopt, "missing");
        refuse(Tag::string("invalid"), "malformed");
        refuse(Tag::int_array({1, 2, 3}), "malformed");
        refuse(Tag::int_array({0, 0, 0, 0}), "zero");
        refuse(Tag::int_array({-1, 0x12345678, INT32_MIN, -1431655766}), "entry 0");
        require(!anvil::import_world(dir, bundle()).value().state.has_entity_identity(), "legacy import still ignores UUIDs");
    });

    suite.run("experience orbs round-trip through Anvil with their value, orbs and age", [&] {
        auto engine = make_engine(bundle(), 5);
        Admissions admit;
        engine->advance(admit({ticket(1, {0, 0}, 1)}));
        // Also orbs of a negative value, which summons keep (client/ench_mending).
        engine->advance(admit({place({3, -1, 3}, blocks::stone()), SummonEntity{"minecraft:experience_orb", {3.5, 0.0, 3.5}, {}, 80, 0, 7, 3, 100},
                              SummonEntity{"minecraft:experience_orb", {6.5, 2.0, 6.5}, {0.0, 0.1, 0.0}, 80, 0, 2477, 1, 0},
                              SummonEntity{"minecraft:experience_orb", {9.5, 0.0, 9.5}, {}, 80, 0, -5, 1, 0},
                              SummonEntity{"minecraft:experience_orb", {12.5, 0.0, 12.5}, {}, 80, 0, -32768, 1, 0}}));
        engine->advance({});
        const auto state = engine->dump();
        const auto target = root / "orbs";
        require(anvil::export_world(state, bundle(), target, {.level_name = "orbs", .seed = 5}).has_value(), "export");
        const auto back = anvil::import_world(target, bundle());
        require(back.has_value(), back ? "" : back.error());
        const auto orbs = [](const WorldDump& w) {
            std::vector<std::tuple<Vec3, Vec3, std::int32_t, std::int32_t, std::int32_t, std::int32_t>> out;
            for (const auto& e : w.overworld().entities)
                if (e.kind == circuit::gameplay::EntityKind::experience_orb) out.emplace_back(e.position, e.velocity, e.orb().experience, e.orb().orbs, e.orb().age, e.orb().health);
            std::ranges::sort(out);
            return out;
        };
        require(orbs(state).size() == 4 && orbs(state) == orbs(back->state)
                    && std::ranges::any_of(orbs(back->state), [](const auto& o) { return std::get<2>(o) == -32768; }),
                "orbs kept with their state (also of -5 and -32768)");
        // An engine restored from the imported world keeps them.
        auto resumed = restore_engine(bundle(), 5, back->state);
        resumed->advance({});
        const auto values = [](const WorldDump& w) {
            std::vector<std::int32_t> out;
            for (const auto& e : w.overworld().entities)
                if (e.kind == circuit::gameplay::EntityKind::experience_orb) out.push_back(e.orb().experience);
            std::ranges::sort(out);
            return out;
        };
        require(values(resumed->dump()) == std::vector<std::int32_t>{-32768, -5, 7, 2477}, "restored with their values");
    });

    suite.run("maps round-trip through Anvil, saved as the official servers save them", [&] {
        auto engine = make_engine(bundle(), 5);
        Admissions admit;
        engine->advance(admit({ticket(1, {0, 0}, 1)}));
        auto state = engine->dump();
        circuit::gameplay::MapData zoomed;
        zoomed.id = 2;
        zoomed.x_center = 320;
        zoomed.z_center = -192;
        zoomed.scale = 1;
        zoomed.locked = true;
        zoomed.colors[5] = 34;
        state.last_map_id = 2;
        state.maps = {circuit::gameplay::MapData{}, zoomed};
        const auto target = root / "maps";
        require(anvil::export_world(state, bundle(), target, {.level_name = "maps", .seed = 5}).has_value(), "export");
        require(std::filesystem::exists(target / "data" / "idcounts.dat") && std::filesystem::exists(target / "data" / "map_0.dat")
                    && std::filesystem::exists(target / "data" / "map_2.dat") && !std::filesystem::exists(target / "data" / "map_1.dat"),
                "idcounts.dat and a file for each map");
        const auto back = anvil::import_world(target, bundle());
        require(back.has_value(), back ? "" : back.error());
        require(back->state.last_map_id == 2 && back->state.maps == state.maps, "the maps and the last id come back");
    });

    const auto drop_world = [&](std::int32_t version, std::int16_t health, std::int16_t fire,
                                bool invulnerable = false, std::int32_t cooldown = 0,
                                std::optional<std::int32_t> damage = {}) {
        auto column = chunk({0, 0}, {block("minecraft:air")});
        column.set("DataVersion", Tag::int_(version));
        const auto source = hand_made_world(root / std::format("drop-{}", version), {{{0, 0}, std::move(column)}}, level_dat(version));
        auto entities = Tag::compound();
        entities.set("DataVersion", Tag::int_(version));
        entities.set("Position", Tag::int_array({0, 0}));
        const auto vector = [](double x, double y, double z) {
            auto list = Tag::list(TagType::double_);
            for (auto v : {x, y, z}) list.push(Tag::double_(v));
            return list;
        };
        auto drop = Tag::compound(), stack = Tag::compound();
        drop.set("id", Tag::string("minecraft:item"));
        drop.set("Pos", vector(1.5, 67, 4.5));
        drop.set("Motion", vector(0, 0, 0));
        drop.set("Age", Tag::short_(14));
        drop.set("Health", Tag::short_(health));
        drop.set("PickupDelay", Tag::short_(7));
        drop.set("Fire", Tag::short_(fire));
        drop.set("Invulnerable", Tag::boolean(invulnerable));
        drop.set("PortalCooldown", Tag::int_(cooldown));
        stack.set("id", Tag::string(damage ? "minecraft:diamond_pickaxe" : "minecraft:stone"));
        stack.set("count", Tag::int_(damage ? 1 : 3));
        if (damage) {
            auto components = Tag::compound();
            components.set("minecraft:max_damage", Tag::int_(100000));
            components.set("minecraft:damage", Tag::int_(*damage));
            stack.set("components", std::move(components));
        }
        drop.set("Item", std::move(stack));
        auto list = Tag::list(TagType::compound);
        list.push(std::move(drop));
        entities.set("Entities", std::move(list));
        write(source / "entities" / "r.0.0.mca", region({{{0, 0}, std::move(entities)}}));
        return source;
    };

    suite.run("Anvil follows the legacy Health zero item across a save and reload", [&] {
        const auto& older = **BundleRegistry::select_for_simulation("java-1.21.4");
        auto source = drop_world(4189, 0, 0);
        const auto check = [&](const fs::path& dir) {
            auto result = anvil::import_world(dir, older);
            require(result.has_value(), result ? "" : result.error());
            const auto& found = result->state.overworld().entities;
            require(found.size() == 1 && found.front().kind == circuit::gameplay::EntityKind::item &&
                    found.front().item().health == 0 && found.front().item().stack.count == 3,
                    "zero health item is still present with all three stones");
            return restore_engine(older, 42, result->state);
        };
        const auto out = root / "drop-out-4189";
        auto engine = check(source);
        require(anvil::export_world(engine->dump(), older, out, {.level_name = "drop", .seed = 42}).has_value(), "export");
        check(out);
    });

    suite.run("Anvil refuses command-summoned items without inferring them from old counters", [&] {
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_simulation(version);
            const std::int16_t hp = selected.protocol == 769 ? 0 : 5;
            auto state = anvil::import_world(drop_world(selected.data_version, hp, 0), selected).value().state;
            auto& e = state.level(DimensionId::overworld).entities.front();
            require(!e.command_summoned_item(), "historical counters have no new provenance");
            e.item().command_summon = true;
            const auto target = root / std::format("command-summon-{}", version);
            const auto failed = anvil::export_world(state, selected, target);
            require(!failed && failed.error().contains("command item origin") &&
                    !fs::exists(target) && !fs::exists(target.string() + ".partial"), "no lossy export");
            e.item().command_summon = false;
            e.item().fire = -1;
            anvil::export_world(state, selected, target).value();
            const auto saved = anvil::import_world(target, selected).value();
            const auto& item = saved.state.overworld().entities.front();
            require(!item.command_summoned_item() && item.item().health == hp && item.item().fire == -1,
                    "ordinary signed counters survive without inferring command origin");
        }
    });

    suite.run("Anvil rejects dormant item portal state before publishing any files", [&] {
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_simulation(version);
            auto state = anvil::import_world(drop_world(selected.data_version, 5, 0), selected).value().state;
            auto& item = state.level(DimensionId::overworld).entities.front().item();
            const auto target = root / std::format("portal-item-{}", version);
            for (bool pending : {false, true}) {
                item.portal = {pending, pending ? 0 : 300};
                const auto failed = anvil::export_world(state, selected, target);
                require(!failed && failed.error().contains("item portal state") &&
                        !fs::exists(target) && !fs::exists(target.string() + ".partial"), "no lossy portal export");
            }
            item.portal = {};
            anvil::export_world(state, selected, target).value();
            const auto saved = anvil::import_world(target, selected).value();
            require(!saved.state.overworld().entities.front().has_item_portal_state(), "no inferred contact");
        }
    });

    suite.run("Anvil preserves signed item health and fire counters on both releases", [&] {
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_simulation(version);
            for (auto [hp, fire] : {std::pair{0, 0}, {-1, -20}, {1, -1}, {7, 6}, {0, -32768}, {32767, 32767}}) {
                const auto source = drop_world(selected.data_version, static_cast<std::int16_t>(hp), static_cast<std::int16_t>(fire));
                const auto check = [&](const fs::path& dir) {
                    auto imported = anvil::import_world(dir, selected);
                    require(imported.has_value(), imported ? "" : imported.error());
                    const auto& found = imported->state.overworld().entities;
                    require(found.size() == 1 && found.front().item().health == hp && found.front().item().fire == fire,
                            std::format("{} item with Health {} and Fire {} survives", version, hp, fire));
                    return restore_engine(selected, 42, imported->state);
                };
                auto engine = check(source);
                const auto target = root / std::format("counters-{}-{}-{}", version, hp, fire);
                const auto saved = anvil::export_world(engine->dump(), selected, target, {.level_name = "counters", .seed = 42});
                require(saved.has_value(), saved ? "" : saved.error());
                check(target);
            }
        }
    });

    suite.run("Anvil reports unrepresentable item invulnerability and portal cooldown", [&] {
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_simulation(version);
            for (bool shield : {true, false}) {
                const auto source = drop_world(selected.data_version, 2, 0, shield, shield ? 0 : 40);
                const auto rejected = anvil::import_world(source, selected);
                const auto field = shield ? "Invulnerable" : "PortalCooldown";
                require(!rejected && rejected.error().contains(field), "strict import explains the unsupported field");
                const auto simplified = anvil::import_world(source, selected, {.unsupported = anvil::Unsupported::substitute});
                require(simplified && simplified->state.overworld().entities.size() == 1 &&
                        simplified->report.unsupported.size() == 1 &&
                        simplified->report.unsupported.begin()->first.contains(field), "substitution is explicit and reported");
            }
        }
    });

    suite.run("Anvil refuses damage that would wrap inside an item stack", [&] {
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_simulation(version);
            const auto check = [&](const fs::path& dir) {
                auto result = anvil::import_world(dir, selected);
                require(result.has_value(), result ? "" : result.error());
                const auto& entities = result->state.overworld().entities;
                require(entities.size() == 1 && entities.front().item().stack.damage == 65535 &&
                        entities.front().item().stack.components.typed().max_damage == 100000,
                        "the largest representable damage and the custom maximum survive");
                return restore_engine(selected, 42, result->state);
            };
            auto engine = check(drop_world(selected.data_version, 5, 0, false, 0, 65535));
            const auto target = root / std::format("damage-{}", version);
            auto saved = anvil::export_world(engine->dump(), selected, target, {.level_name = "damage", .seed = 42});
            require(saved.has_value(), saved ? "" : saved.error());
            check(target);
            const auto source = drop_world(selected.data_version, 5, 0, false, 0, 65536);
            const auto rejected = anvil::import_world(source, selected);
            require(!rejected && rejected.error().contains("minecraft:damage"),
                    "damage above 65535 cannot be rounded down even when below the custom maximum");
            const auto simplified = anvil::import_world(source, selected, {.unsupported = anvil::Unsupported::substitute});
            require(simplified && simplified->state.overworld().entities.empty() && simplified->report.unsupported.size() == 1 &&
                    simplified->report.unsupported.begin()->first.contains("minecraft:damage"),
                    "substitution reports the dropped stack instead of silently repairing it");
        }
    });

    suite.run("Anvil export requires a terrain column for every entity in both identity modes", [&] {
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_simulation(version);
            const auto first = anvil::import_world(drop_world(selected.data_version, 5, 0), selected);
            require(first && first->report.entities == 1, "one item in the origin column");
            for (const bool persistent : {false, true}) {
                auto state = first->state;
                auto& level = state.level(DimensionId::overworld);
                auto& item = level.entities.front();
                if (persistent) {
                    state.entity_namespace = circuit::entity::Uuid{1, 2};
                    item.uuid = {3, 4};
                }
                const anvil::ExportOptions options{.expected_entity_namespace = state.entity_namespace};
                const auto target = root / (persistent ? "owned-uuid" : "owned") / version;
                for (const Vec3 pos : {Vec3{-0.2, 67, 0}, Vec3{16.2, 67, 0}, Vec3{0, 67, -0.2}, Vec3{0, 67, 16.2}}) {
                    item.position = pos;
                    const auto failed = anvil::export_world(state, selected, target, options);
                    require(!failed && failed.error().contains("entity outside the exported chunks") &&
                            !fs::exists(target) && !fs::exists(target.string() + ".partial"), "no partial world or omitted entity");
                }
                // A supplied terrain record, even if unloaded, lets the item round-trip.
                level.chunks.push_back({.pos = {0, 1}, .level = ChunkLevel::unloaded});
                const auto saved = anvil::export_world(state, selected, target, options);
                require(saved && saved->entities == 1 && saved->chunks == 2, "export both columns and the item");
                const auto back = anvil::import_world(target, selected, {.entity_namespace = state.entity_namespace});
                require(back && back->report.entities == 1 && back->state.overworld().entities.front().position == item.position &&
                        back->state.overworld().entities.front().uuid == item.uuid, "preserve position and identity mode");
            }
        }
    });

    suite.run("Anvil export cannot hide a missing entity owner with a repeated terrain column", [&] {
        auto state = anvil::import_world(drop_world(4440, 5, 0), bundle()).value().state;
        auto& level = state.level(DimensionId::overworld);
        level.chunks.push_back(level.chunks.front());
        auto neighbor = level.entities.front();
        neighbor.position.x = 16.25;
        neighbor.id.value = state.next_entity_id++;
        level.entities.push_back(std::move(neighbor));
        const auto target = root / "duplicate-owner";
        const auto failed = anvil::export_world(state, bundle(), target);
        require(!failed && !fs::exists(target) && !fs::exists(target.string() + ".partial"),
                "two appearances of the first entity cannot stand in for the missing second entity");
    });

    const auto rotation_world = [&](const VersionBundle& selected, bool waiting, std::optional<Tag> rotation = {}) {
        auto column = chunk({0, 0}, {block("minecraft:air")});
        column.set("DataVersion", Tag::int_(selected.data_version));
        const auto dir = hand_made_world(root / "angles", {{{0, 0}, column}}, level_dat(selected.data_version));
        const ChunkPos pos{waiting ? 1 : 0, 0};
        auto drop = stone_drop(waiting ? 16.125 : 15.875);
        if (rotation) drop.set("Rotation", std::move(*rotation));
        write_drop(dir / "entities/r.0.0.mca", selected, drop, pos, pos);
        return dir;
    };

    suite.run("Anvil refuses unsupported animal state including malformed feeding tags", [&] {
        const circuit::entity::Uuid ns{3, 4};
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_replay(version, player_rules);
            for (auto kind : {EntityKind::chicken, EntityKind::cow, EntityKind::sheep}) {
                const auto name = std::string(entity_kind_name(kind));
                auto column = chunk({0, 0}, {block("minecraft:air")});
                column.set("DataVersion", Tag::int_(selected.data_version));
                const auto input = hand_made_world(root / "feeding", {{{0, 0}, column}}, level_dat(selected.data_version));
                for (int fault : {0, 1, 2}) {
                    auto actor = Tag::compound();
                    actor.set("id", Tag::string(name));
                    actor.set("UUID", Tag::int_array({0, 0, 0, 7}));
                    actor.set("Pos", double_list(1.5, 1, 1.5));
                    actor.set("Motion", double_list(0, 0, 0));
                    for (auto flag : {"NoAI", "NoGravity", "PersistenceRequired"}) actor.set(flag, Tag::byte(1));
                    actor.set("Age", Tag::int_(0));
                    actor.set("InLove", Tag::int_(0));
                    if (kind == EntityKind::chicken) actor.set("EggLayTime", Tag::int_(6800));
                    actor.set("ForcedAge", fault == 1 ? Tag::float_(33) : Tag::int_(33));
                    actor.set("LoveCause", fault == 2 ? Tag::int_array({0, 0, 1}) : Tag::int_array({0, 0, 0, 1}));
                    write_drop(input / "entities/r.0.0.mca", selected, actor, {}, {});
                    const auto strict = anvil::import_world(input, selected, {.entity_namespace = ns});
                    require(!strict && strict.error().contains("entity " + name + " (1)"), "no implicit substitution");
                    auto replaced = anvil::import_world(input, selected, {.unsupported = anvil::Unsupported::substitute,
                                                                          .entity_namespace = ns});
                    require(replaced && replaced->report.unsupported.at("entity " + name) == 1 &&
                            replaced->report.entities == 0 && replaced->state.overworld().entities.empty(),
                            "one explicit unsupported animal, no partial payload");
                    auto& state = replaced->state;
                    auto& e = state.level(DimensionId::overworld).entities.emplace_back(kind);
                    e.id = {state.next_entity_id++};
                    e.uuid = {0, 7};
                    e.position = {1.5, 1, 1.5};
                    e.seeded = true;
                    e.own_random = 19;
                    e.animal() = {{0, 0, {}, true}, true, 33, PlayerKey{0, 1}};
                    if (kind == EntityKind::chicken) e.animal().timers.egg_lay_time = 6800;
                    const auto output = root / "animal-out";
                    const auto saved = anvil::export_world(state, selected, output, {.expected_entity_namespace = ns});
                    require(!saved && saved.error().contains("inactive entity kind") && !fs::exists(output) &&
                            !fs::exists(output.string() + ".partial"), "no lossy export");
                }
            }
        }
    });

    suite.run("Anvil item rotation preserves both float words on either side of the terrain edge", [&] {
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_replay(version, identity_rules);
            const anvil::ImportOptions options{.entity_namespace = circuit::entity::Uuid{3, 4}};
            for (bool waiting : {false, true}) {
                const auto absent = anvil::import_world(rotation_world(selected, waiting), selected, options);
                require(absent && absent->state.overworld().entities.at(0).item().rotation.bits() == 0, "absent angles use positive zero");
                for (auto pair : {ItemRotation{375.125f, -92.25f}, ItemRotation{-0.0f, 0}, ItemRotation{0, -0.0f},
                                  ItemRotation{std::numeric_limits<float>::denorm_min(), std::numeric_limits<float>::max()}}) {
                    const auto input = rotation_world(selected, waiting, angles({pair.yaw, pair.pitch}));
                    const auto check = [&](const fs::path& path) {
                        auto result = anvil::import_world(path, selected, options);
                        require(result && result->report.entities == 1 && result->report.chunks == 1, "no added terrain or lost item");
                        const auto& drop = result->state.overworld().entities.at(0);
                        require(drop.uuid == circuit::entity::Uuid{0, 7} && drop.item().rotation.bits() == pair.bits(),
                                "same item, exact yaw and pitch");
                        return std::move(result->state);
                    };
                    const auto state = check(input);
                    const auto target = root / std::format("angles-{}-{}-{}", version, waiting, pair.bits());
                    require(anvil::export_world(state, selected, target, {.expected_entity_namespace = state.entity_namespace}).has_value(),
                            "export both angles");
                    check(target);
                }
            }
        }
    });

    suite.run("Anvil never turns an owned or customized snowball into an unowned throw", [&] {
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_replay(version, portal_rules);
            const auto input = rotation_world(selected, false);
            auto ball = Tag::compound();
            ball.set("id", Tag::string("minecraft:snowball"));
            ball.set("UUID", Tag::int_array({1, 2, 3, 4}));
            ball.set("Pos", double_list(1, 67, 1.5));
            ball.set("Motion", double_list(1, 0, 0));
            auto item = Tag::compound();
            item.set("id", Tag::string("minecraft:snowball"));
            item.set("count", Tag::int_(1));
            ball.set("Item", item);
            const auto write = [&](const Tag& incoming) {
                write_drop(input / "entities/r.0.0.mca", selected, incoming, {}, {});
            };
            const anvil::ImportOptions options{.entity_namespace = circuit::entity::Uuid{3, 4}};
            write(ball);
            auto plain = anvil::import_world(input, selected, options).value();
            auto& actor = plain.state.level(DimensionId::overworld).entities.at(0);
            require(!actor.snowball().thrown, "a plain native stack has no owner");
            actor.snowball().thrown = SnowballThrow{{88, 99}, 90, 0, true};
            const auto target = root / std::format("player-snowball-{}", version);
            const auto failed = anvil::export_world(plain.state, selected, target,
                                                     {.expected_entity_namespace = options.entity_namespace});
            require(!failed && failed.error().contains("player snowball state") &&
                    !fs::exists(target) && !fs::exists(target.string() + ".partial"), "reject before publication");
            const auto deny = [&](const char* field, Tag payload) {
                auto incoming = ball;
                incoming.set(field, std::move(payload));
                write(incoming);
                const auto refused = anvil::import_world(input, selected, options);
                require(!refused && refused.error().contains("owned or customized snowball (1)"), "no silent import");
                auto replace = options;
                replace.unsupported = anvil::Unsupported::substitute;
                const auto omitted = anvil::import_world(input, selected, replace);
                require(omitted && omitted->report.unsupported.at("owned or customized snowball") == 1 &&
                        omitted->state.overworld().entities.empty(), "whole unsupported throw reported");
            };
            deny("Owner", Tag::int_array({10, 20, 30, 40}));
            deny("OwnerUUID", Tag::string("malformed"));
            deny("owner", Tag::byte(0));
            deny("item", item);
            item.set("count", Tag::int_(2));
            deny("Item", item);
            item.set("count", Tag::int_(1));
            item.set("components", Tag::compound());
            deny("Item", item);
        }
    });

    suite.run("Anvil refuses to erase a player arrow profile or silently substitute a plain arrow", [&] {
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_replay(version, portal_rules);
            const auto input = rotation_world(selected, false);
            auto arrow = Tag::compound();
            arrow.set("id", Tag::string("minecraft:arrow"));
            arrow.set("UUID", Tag::int_array({1, 2, 3, 4}));
            arrow.set("Pos", double_list(1, 67, 1.5));
            arrow.set("Motion", double_list(1, 0, 0));
            arrow.set("pickup", Tag::byte(0));
            arrow.set("damage", Tag::double_(2.0));
            write_drop(input / "entities/r.0.0.mca", selected, arrow, {}, {});
            const anvil::ImportOptions options{.entity_namespace = circuit::entity::Uuid{3, 4}};
            auto plain = anvil::import_world(input, selected, options).value();
            auto& actor = plain.state.level(DimensionId::overworld).entities.at(0);
            require(!actor.arrow().shot, "no inferred owner");
            actor.arrow().shot = PlayerArrow{{88, 99}};
            const auto target = root / std::format("player-arrow-{}", version);
            const auto failed = anvil::export_world(plain.state, selected, target,
                                                     {.expected_entity_namespace = options.entity_namespace});
            require(!failed && failed.error().contains("player arrow state") &&
                    !fs::exists(target) && !fs::exists(target.string() + ".partial"), "reject before publication");
            const auto deny = [&](const char* field, Tag tag) {
                auto incoming = arrow;
                incoming.set(field, std::move(tag));
                write_drop(input / "entities/r.0.0.mca", selected, incoming, {}, {});
                const auto refused = anvil::import_world(input, selected, options);
                require(!refused && refused.error().contains("owned or customized arrow (1)"), "no silent import");
                auto replacement = options;
                replacement.unsupported = anvil::Unsupported::substitute;
                const auto omitted = anvil::import_world(input, selected, replacement);
                require(omitted && omitted->report.unsupported.size() == 1 &&
                        omitted->report.unsupported.at("owned or customized arrow") == 1 &&
                        omitted->report.entities == 0 && omitted->state.overworld().entities.empty(),
                        "omit the entire entity only with a report");
            };
            deny("Owner", Tag::int_array({10, 20, 30, 40}));
            deny("owner", Tag::string("broken"));
            deny("weapon", Tag::compound());
            deny("pickup", Tag::byte(1));
            deny("pickup", Tag::string("0"));
            deny("crit", Tag::boolean(true));
            deny("PierceLevel", Tag::byte(1));
            deny("damage", Tag::double_(4.0));
            deny("item", Tag::compound());
        }
    });

    suite.run("Anvil item NoGravity is independent of command and portal state at either side of a first load", [&] {
        const anvil::ImportOptions options{.entity_namespace = circuit::entity::Uuid{3, 4}};
        const anvil::ExportOptions output{.expected_entity_namespace = options.entity_namespace};
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) for (bool waiting : {false, true}) {
            const auto& selected = **BundleRegistry::select_for_replay(version, portal_rules);
            const auto& previous = **BundleRegistry::select_for_replay(version, player_rules);
            const ChunkPos pos{waiting ? 1 : 0, 0};
            const auto input = rotation_world(selected, waiting);
            for (int value : {-1, 0, 1}) {
                auto drop = stone_drop(waiting ? 16.125 : 15.875);
                if (value >= 0) drop.set("NoGravity", Tag::byte(static_cast<std::int8_t>(value)));
                write_drop(input / "entities/r.0.0.mca", selected, drop, pos, pos);
                const auto expected = value == 1;
                const auto check = [&](const fs::path& source) {
                    auto result = anvil::import_world(source, selected, options);
                    require(result && result->report.entities == 1 && result->report.chunks == 1, "one item and one terrain column");
                    const auto& e = result->state.overworld().entities.at(0);
                    require(e.uuid == circuit::entity::Uuid{0, 7} && e.gravity_free_item() == expected &&
                            !e.command_summoned_item() && !e.has_item_portal_state() && e.velocity == Vec3{0.2, 0, 0},
                            "independent gravity, velocity and provenance");
                    return std::move(result->state);
                };
                auto state = check(input);
                const auto target = root / std::format("item-gravity-{}-{}-{}", version, waiting, value);
                require(anvil::export_world(state, selected, target, output).has_value(), "write drop");
                check(target);

                // This fixture has one small entity chunk in the first payload sector.
                const auto region = read(target / "entities/r.0.0.mca");
                require(region.size() >= 12288 && region[8196] == std::byte{2}, "zlib entity chunk");
                std::vector<std::byte> raw(16384);
                uLongf length = raw.size();
                require(uncompress(reinterpret_cast<Bytef*>(raw.data()), &length,
                                   reinterpret_cast<const Bytef*>(region.data() + 8197), region.size() - 8197) == Z_OK,
                        "decompress entity chunk");
                raw.resize(length);
                circuit::protocol::Reader reader(raw);
                std::string name;
                const auto tag = nbt::read_named(reader, name);
                const auto* list = tag ? tag->find("Entities") : nullptr;
                require(list && list->items().size() == 1, "single entity in native file");
                const auto* flag = list->items()[0].find("NoGravity");
                require(expected ? flag && *flag == Tag::byte(1) : !flag, "only encode true and only as a byte");

                require(anvil::import_world(input, previous, options).has_value() == !expected &&
                        anvil::import_world(input, selected).has_value() == !expected, "legacy rules and anonymous imports");
                if (!expected) continue;
                auto relaxed = options;
                relaxed.unsupported = anvil::Unsupported::substitute;
                const auto replaced = anvil::import_world(input, previous, relaxed);
                require(replaced && replaced->report.unsupported.size() == 1 &&
                        !replaced->state.overworld().entities.at(0).gravity_free_item(), "v14 explicitly substitutes gravity");
                const auto bad = root / "cannot-export-item-gravity";
                const auto reject = [&](const VersionBundle& bundle) {
                    require(!anvil::export_world(state, bundle, bad, output) &&
                            !fs::exists(bad) && !fs::exists(bad.string() + ".partial"), "cannot erase item fields");
                };
                reject(previous);
                auto& item = state.level(DimensionId::overworld).entities.at(0).item();
                item.portal = {false, -1};
                reject(selected);
                item.portal = {false, 0, true};
                reject(selected);
                item.portal = {};
                item.command_summon = true;
                reject(selected);
                item.command_summon = false;
                state.level(DimensionId::overworld).entities.front().velocity.y = std::numeric_limits<double>::infinity();
                reject(selected);
            }
        }
    });

    suite.run("Anvil preserves a private pickup recipient independently of the item UUID", [&] {
        const anvil::ImportOptions options{.entity_namespace = circuit::entity::Uuid{3, 4}};
        const anvil::ExportOptions output{.expected_entity_namespace = options.entity_namespace};
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_replay(version, portal_rules);
            const auto& previous = **BundleRegistry::select_for_replay(version, player_rules);
            const auto input = rotation_world(selected, false);
            const auto set = [&](Tag value, const char* field = "Owner") {
                auto drop = stone_drop(15.875);
                drop.set(field, std::move(value));
                write_drop(input / "entities/r.0.0.mca", selected, drop, {}, {});
            };
            auto relaxed = options;
            relaxed.unsupported = anvil::Unsupported::substitute;
            const auto uuid = Tag::int_array({-1909943975, 540293654, -1766219866, 931433275});
            set(uuid);
            const auto read = [&](const fs::path& dir) {
                auto got = anvil::import_world(dir, selected, options);
                require(got && got->report.entities == 1 && got->report.unsupported.empty(), got ? "one item" : got.error());
                const auto& e = got->state.overworld().entities.at(0);
                require(e.uuid == circuit::entity::Uuid{0, 7} &&
                        e.item_owner() == circuit::contracts::PlayerKey{0x8e28915920343a16ULL, 0x96b99fa637848b3bULL},
                        "signed words and distinct identities");
                return std::move(got->state);
            };
            auto state = read(input);
            const auto dir = root / std::format("item-owner-{}", version);
            require(anvil::export_world(state, selected, dir, output).has_value(), "write native Owner");
            (void)read(dir);
            require(!anvil::import_world(dir, previous, options) && !anvil::import_world(dir, selected),
                    "recipient requires v15 with identities");
            for (const auto& bad : {Tag::int_array({1, 2}), Tag::int_array({0, 0, 0, 0}), Tag::string("invalid")}) {
                set(bad);
                const auto failed = anvil::import_world(input, selected, options);
                require(!failed && failed.error().contains("Owner"), "malformed recipient");
                const auto skipped = anvil::import_world(input, selected, relaxed);
                require(skipped && skipped->state.overworld().entities.empty() && !skipped->report.unsupported.empty(),
                        "never substitute a public drop");
            }
            const circuit::entity::Uuid source{0x8e28915920343a16ULL, 0x96b99fa637848b3bULL};
            set(uuid, "Thrower");
            auto thrown = anvil::import_world(input, selected, options);
            require(thrown && thrown->report.unsupported.empty() && thrown->state.overworld().entities.size() == 1 &&
                    !thrown->state.overworld().entities.front().item_owner() &&
                    thrown->state.overworld().entities.front().item_thrower() == source, "source is not a pickup restriction");
            require(!anvil::import_world(input, previous, options) && !anvil::import_world(input, selected),
                    "throwers require v15 with persistent identities");
            auto& actor = thrown->state.level(DimensionId::overworld).entities.front();
            const circuit::contracts::PlayerKey recipient{0x100000002ULL, 0x300000004ULL};
            require(actor.set_item_owner(recipient), "a separate pickup recipient");
            const auto both = root / std::format("item-source-{}", version);
            require(anvil::export_world(thrown->state, selected, both, output).has_value(), "write both UUIDs");
            auto again = anvil::import_world(both, selected, options);
            require(again && again->report.unsupported.empty() &&
                    again->state.overworld().entities.at(0).item_thrower() == source &&
                    again->state.overworld().entities.at(0).item_owner() == recipient,
                    "persistent item UUIDs remain independent across a cold restore");
            for (auto bad : {Tag::int_array({1, 2}), Tag::int_array({0, 0, 0, 0}), Tag::string("invalid")}) {
                set(std::move(bad), "Thrower");
                const auto no = anvil::import_world(input, selected, options);
                require(!no && no.error().contains("Thrower"), "malformed thrower");
                const auto skipped = anvil::import_world(input, selected, relaxed);
                require(skipped && skipped->state.overworld().entities.empty() && !skipped->report.unsupported.empty(),
                        "substitution skips an item with an invalid source");
            }
        }
    });

    suite.run("Anvil retains hosted item portal cooldowns with persistent identities on both releases", [&] {
        const anvil::ImportOptions options{.entity_namespace = circuit::entity::Uuid{3, 4}};
        const anvil::ExportOptions output{.expected_entity_namespace = options.entity_namespace};
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_replay(version, portal_rules);
            const auto& previous = **BundleRegistry::select_for_replay(version, player_rules);
            const auto input = rotation_world(selected, false);
            for (int ticks : {1, 299, 300, INT32_MAX}) {
                auto drop = stone_drop(15.875);
                drop.set("NoGravity", Tag::byte(1));
                drop.set("PortalCooldown", Tag::int_(ticks));
                write_drop(input / "entities/r.0.0.mca", selected, drop, {}, {});
                const auto read = [&](const fs::path& dir) {
                    auto loaded = anvil::import_world(dir, selected, options);
                    require(loaded && loaded->report.entities == 1 && loaded->report.unsupported.empty(),
                            loaded ? "one hosted item" : loaded.error());
                    const auto& e = loaded->state.overworld().entities.at(0);
                    require(e.item().portal == ItemPortalState{false, ticks} && e.gravity_free_item() &&
                            e.uuid == circuit::entity::Uuid{0, 7}, "cooldown, gravity and identity are independent");
                    return std::move(loaded->state);
                };
                auto state = read(input);
                const auto dir = root / std::format("item-cooldown-{}-{}", version, ticks);
                const auto saved = anvil::export_world(state, selected, dir, output);
                require(saved.has_value(), saved ? "" : saved.error());
                (void)read(dir);
                const auto old = anvil::import_world(dir, previous, options);
                require(!old && old.error().contains("item entity with PortalCooldown"), "legacy reader refuses the field");
            }
            for (const auto& bad : {Tag::byte(0), Tag::short_(300), Tag::long_(1), Tag::int_(-1), Tag::string("300")}) {
                auto drop = stone_drop(15.875);
                drop.set("PortalCooldown", bad);
                write_drop(input / "entities/r.0.0.mca", selected, drop, {}, {});
                const auto failed = anvil::import_world(input, selected, options);
                require(!failed && failed.error().contains("item entity with PortalCooldown"), "invalid signed Int field");
            }
        }
    });

    suite.run("Anvil gravity does not imply item travel and never erases a pending End return", [&] {
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) for (bool waiting : {false, true}) {
            const auto& selected = **BundleRegistry::select_for_replay(version, portal_rules);
            const ChunkPos pos{waiting ? 1 : 0, 0};
            const auto input = rotation_world(selected, waiting);
            auto drop = stone_drop(waiting ? 16.125 : 15.875);
            drop.set("NoGravity", Tag::byte(1));
            drop.set("PortalCooldown", Tag::int_(waiting ? 299 : -1));
            write_drop(input / "entities/r.0.0.mca", selected, drop, pos, pos);
            anvil::ImportOptions options{.entity_namespace = circuit::entity::Uuid{3, 4}};
            const auto rejected = anvil::import_world(input, selected, options);
            require(!rejected && rejected.error().contains("item entity with PortalCooldown (1)"),
                    "a gravity flag cannot hide a negative or unhosted cooldown");
            options.unsupported = anvil::Unsupported::substitute;
            auto read = anvil::import_world(input, selected, options);
            require(read && read->report.unsupported.size() == 1 &&
                    read->report.unsupported.at("item entity with PortalCooldown") == 1 &&
                    read->report.entities == 1, "only the requested cooldown replacement is reported");
            auto& state = read->state;
            auto& surface = state.level(DimensionId::overworld);
            auto& entity = surface.entities.front();
            require(entity.gravity_free_item() && !entity.has_item_portal_state() &&
                    entity.uuid == circuit::entity::Uuid{0, 7}, "retain the flag and identity without inventing a transfer");
            if (waiting) continue;

            // An actual return originates in a generated End column.
            entity.item().portal = {false, 0, true};
            auto moved = surface;
            moved.dimension = DimensionId::the_end;
            surface.entities.clear();
            state.level(DimensionId::the_end) = std::move(moved);
            const auto bad = root / "cannot-export-pending-return";
            const auto saved = anvil::export_world(state, selected, bad, {.expected_entity_namespace = options.entity_namespace});
            require(!saved && saved.error().contains("overworld only") && !fs::exists(bad) &&
                    !fs::exists(bad.string() + ".partial"), "a returning drop cannot be lost during dimension filtering");
        }
    });

    suite.run("Anvil rejects malformed item NoGravity without an explicit substitution", [&] {
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) for (bool waiting : {false, true}) {
            const auto& selected = **BundleRegistry::select_for_replay(version, portal_rules);
            const ChunkPos pos{waiting ? 1 : 0, 0};
            const auto input = rotation_world(selected, waiting);
            for (const auto& flag : {Tag::byte(2), Tag::byte(-1), Tag::int_(1), Tag::short_(0), Tag::string("true")}) {
                auto drop = stone_drop(waiting ? 16.125 : 15.875);
                drop.set("NoGravity", flag);
                write_drop(input / "entities/r.0.0.mca", selected, drop, pos, pos);
                anvil::ImportOptions options{.entity_namespace = circuit::entity::Uuid{3, 4}};
                const auto rejected = anvil::import_world(input, selected, options);
                require(!rejected && rejected.error().contains("item entity with invalid NoGravity (1)"), "malformed flag");
                options.unsupported = anvil::Unsupported::substitute;
                const auto replaced = anvil::import_world(input, selected, options);
                require(replaced && replaced->report.unsupported.size() == 1 &&
                        replaced->report.unsupported.at("item entity with invalid NoGravity") == 1 &&
                        replaced->report.entities == 1 && !replaced->state.overworld().entities.at(0).gravity_free_item(),
                        "one reported default and no lost entity");
            }
        }
    });

    suite.run("Anvil item rotation follows drops across a column edge and through first load", [&] {
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) for (bool waiting : {false, true}) {
            const auto& selected = **BundleRegistry::select_for_replay(version, identity_rules);
            const anvil::ImportOptions options{.entity_namespace = circuit::entity::Uuid{3, 4}};
            const ItemRotation pair{91.25f, -0.0f};
            const auto input = rotation_world(selected, waiting, angles({pair.yaw, pair.pitch}));
            const auto imported = anvil::import_world(input, selected, options);
            require(imported.has_value(), imported ? "" : imported.error());
            auto engine = restore_engine(selected, 42, imported->state);
            Admissions admit;
            engine->advance(admit({ticket(1, {0, 0}, 1)}));
            for (Tick t = 0; t < reload_resume; ++t) engine->advance({});
            const auto state = engine->dump();
            const auto& drop = state.overworld().entities.at(0);
            const auto& original = imported->state.overworld().entities.at(0);
            require((drop.id == original.id) == waiting, "a reload replaces the logical id, a first load keeps it");
            require(drop.position.x >= 16 && drop.position.x > original.position.x, "item moved into or within the new column");
            require(drop.item().rotation.bits() == pair.bits(), "motion preserves both angles");
            const auto target = root / (waiting ? "first-load" : "crossed") / version;
            const auto saved = anvil::export_world(state, selected, target, {.expected_entity_namespace = options.entity_namespace});
            require(saved && saved->entities == 1, saved ? "one entity" : saved.error());
            const auto back = anvil::import_world(target, selected, options);
            require(back && back->report.entities == 1, "reimport one entity");
            const auto& after = back->state.overworld().entities.at(0);
            require(after.position == drop.position && after.uuid == circuit::entity::Uuid{0, 7} &&
                    after.item().rotation.bits() == pair.bits(), "same identity and angles in the destination column");
        }
    });

    suite.run("Anvil item rotation reports invalid pairs and never emits nonfinite angles", [&] {
        const auto nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
        auto doubles = Tag::list(TagType::double_);
        doubles.push(Tag::double_(1));
        doubles.push(Tag::double_(2));
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_simulation(version);
            for (bool waiting : {false, true}) {
                for (const auto& tag : {Tag::int_(0), doubles, angles({}), angles({1}), angles({1, 2, 3}),
                                        angles({nan, 1}), angles({2, -inf})}) {
                    const auto dir = rotation_world(selected, waiting, tag);
                    const auto rejected = anvil::import_world(dir, selected);
                    require(!rejected && rejected.error().contains("item entity with invalid Rotation (1)"), "reject a bad pair");
                    const auto replaced = anvil::import_world(dir, selected, {.unsupported = anvil::Unsupported::substitute,
                                                                              .entity_namespace = circuit::entity::Uuid{3, 4}});
                    require(replaced && replaced->report.unsupported.size() == 1 &&
                            replaced->report.unsupported.at("item entity with invalid Rotation") == 1 &&
                            replaced->report.chunks == 1 && replaced->report.entities == 1, "one explicit substitution");
                    const auto& drop = replaced->state.overworld().entities.at(0);
                    require(drop.uuid == circuit::entity::Uuid{0, 7} && drop.item().stack.count == 1 && drop.item().rotation.bits() == 0,
                            "reset the complete angle pair and retain the item");
                }
                const auto dir = rotation_world(selected, waiting);
                const auto target = root / "invalid-angles";
                for (bool persistent : {false, true}) {
                    anvil::ImportOptions options;
                    if (persistent) options.entity_namespace = circuit::entity::Uuid{3, 4};
                    auto state = anvil::import_world(dir, selected, options).value().state;
                    for (auto pair : {ItemRotation{0, nan}, ItemRotation{inf, 1}}) {
                        state.level(DimensionId::overworld).entities.front().item().rotation = pair;
                        const auto failed = anvil::export_world(state, selected, target, {.expected_entity_namespace = state.entity_namespace});
                        require(!failed && failed.error().contains("item rotation") && !fs::exists(target) &&
                                !fs::exists(target.string() + ".partial"), "no export for invalid native angles in either identity mode");
                    }
                }
            }
        }
    });

    suite.run("Anvil waiting items cross a terrain edge without generating a column", [&] {
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_simulation(version);
            for (const bool persistent : {false, true}) {
                auto state = anvil::import_world(drop_world(selected.data_version, 5, -1), selected).value().state;
                auto& level = state.level(DimensionId::overworld);
                if (persistent) state.entity_namespace = circuit::entity::Uuid{3, 4};
                auto item = level.entities.front();
                level.entities.clear();
                item.item().age = 0;
                item.velocity = {0.2, 0.125, -0.1};
                for (auto pos : {Vec3{16.2, 67, 1.5}, Vec3{16.2, 67, 9.5}, Vec3{-0.2, 67, 3.5},
                                 Vec3{1.5, 67, -0.2}, Vec3{15.5, 67, 16.0}}) {
                    item.position = pos;
                    item.id = EntityId{state.next_entity_id++};
                    if (persistent) item.uuid = {7, item.id.value};
                    level.entities.push_back(item);
                }
                const auto target = root / (persistent ? "waiting-uuid" : "waiting") / version;
                const auto saved = anvil::export_world(state, selected, target, {.expected_entity_namespace = state.entity_namespace});
                require(saved && saved->chunks == 1 && saved->entities == 5, saved ? "all items exported" : saved.error());
                require(fs::exists(target / "entities/r.-1.0.mca") && fs::exists(target / "entities/r.0.-1.mca") &&
                        std::distance(fs::directory_iterator(target / "region"), fs::directory_iterator{}) == 1,
                        "separate negative regions contain only entity data");
                for (auto policy : {anvil::Unsupported::reject, anvil::Unsupported::substitute}) {
                    const auto limited = anvil::import_world(target, selected, {.unsupported = policy, .max_chunks = 4});
                    require(!limited && limited.error().contains("more than 4 chunks"), "each distinct waiting column counts once");
                }
                const auto back = anvil::import_world(target, selected, {.max_chunks = 5, .entity_namespace = state.entity_namespace});
                require(back && back->report.chunks == 1 && back->report.entities == 5 &&
                        back->state.overworld().chunks.size() == 1 && back->report.unsupported.empty(), "no terrain added");
                for (const auto& expected : level.entities) {
                    const auto& entries = back->state.overworld().entities;
                    const auto it = std::ranges::find_if(entries, [&](const auto& e) { return e.position == expected.position; });
                    require(it != entries.end() && it->uuid == expected.uuid && it->velocity == expected.velocity &&
                            it->item() == expected.item() && !it->tick_count && !it->returns, "restore each original drop exactly once");
                }
            }
        }
    });

    suite.run("Anvil waiting items cannot use other waiting items as terrain or bypass state validation", [&] {
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_simulation(version);
            auto original = anvil::import_world(drop_world(selected.data_version, 5, 0), selected).value().state;
            auto& first = original.level(DimensionId::overworld).entities.front();
            first.position = {16.25, 67, 3.5};
            first.item().age = 0;
            const auto target = root / "invalid-waiting" / version;
            const auto reject = [&](auto change) {
                auto state = original;
                auto& entries = state.level(DimensionId::overworld).entities;
                change(entries.front());
                const auto failed = anvil::export_world(state, selected, target);
                require(!failed && !fs::exists(target) && !fs::exists(target.string() + ".partial"), "refuse invalid waiting item");
            };
            reject([](auto& e) { e.tick_count = 1; });
            reject([](auto& e) { e.returns = 2; });
            reject([](auto& e) { e.set_kind(EntityKind::snowball); });
            reject([](auto& e) { e.position.x = 17; });
            reject([](auto& e) { e.position.z = 16; });
            reject([](auto& e) { e.position.y = -129; });
            reject([](auto& e) { e.item().stack.count = 0; });
            reject([](auto& e) { e.velocity.z = std::numeric_limits<double>::infinity(); });
            reject([](auto& e) { e.piston_push.x = 0.52; });
            reject([](auto& e) { e.piston_tick = 101; });
            reject([](auto& e) { e.fall_distance = -1; });
            auto second = first;
            second.position.z = 9.5;
            auto& entries = original.level(DimensionId::overworld).entities;
            entries.push_back(second);
            require(!anvil::export_world(original, selected, target), "legacy UUIDs cannot share an entity id");
            entries.back().id = EntityId{original.next_entity_id++};
            entries.back().position.x = 32.25;
            require(!anvil::export_world(original, selected, target), "a waiting slot cannot support another slot");
        }
    });

    suite.run("Anvil waiting items require an absent terrain record and a matching entity slot", [&] {
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_simulation(version);
            auto source = chunk({31, 0}, {block("minecraft:air")});
            source.set("DataVersion", Tag::int_(selected.data_version));
            const auto dir = hand_made_world(root / "waiting-input" / version, {{{31, 0}, source}}, level_dat(selected.data_version));
            const auto drop = stone_drop(512.2);
            const auto path = dir / "entities/r.1.0.mca";
            const auto put = [&](const Tag& entry, ChunkPos slot = {32, 0}, bool duplicate = false) {
                write_drop(path, selected, entry, {32, 0}, slot, duplicate);
            };
            put(drop);
            const auto good = anvil::import_world(dir, selected, {.entity_namespace = circuit::entity::Uuid{3, 4}});
            require(good && good->report.chunks == 1 && good->report.entities == 1 &&
                    good->state.overworld().entities.front().uuid == circuit::entity::Uuid{0, 7}, "item across a region seam");
            require(!anvil::import_world(dir, selected, {.entity_namespace = circuit::entity::Uuid{3, 4}, .reserved_players = {{0, 7}}}),
                    "waiting UUIDs are reserved");
            put(drop, {32, 0}, true);
            require(!anvil::import_world(dir, selected) &&
                    !anvil::import_world(dir, selected, {.entity_namespace = circuit::entity::Uuid{3, 4}}), "duplicate waiting UUID");
            put(drop, {33, 0});
            require(!anvil::import_world(dir, selected), "entity region slot differs from Position");
            const auto reject = [&](std::string field, Tag tag) {
                auto invalid = drop;
                invalid.set(std::move(field), std::move(tag));
                put(invalid);
                require(!anvil::import_world(dir, selected), "incorrect item or owner");
            };
            reject("id", Tag::string("minecraft:snowball"));
            reject("Age", Tag::short_(1));
            reject("Age", Tag::string("0"));
            reject("PickupDelay", Tag::short_(-1));
            reject("UUID", Tag::int_array({0, 0, 0, 0}));
            reject("Pos", double_list(511.2, 67, 1.5));
            reject("Motion", double_list(0, std::numeric_limits<double>::quiet_NaN(), 0));
            reject("Pos", double_list(513.2, 67, 1.5));
            reject("Pos", double_list(512.2, 67, 16.5));
            put(drop);
            fs::copy_file(path, dir / "entities/r.01.0.mca");
            require(!anvil::import_world(dir, selected), "region aliases cannot import the same slot twice");
            fs::remove(dir / "entities/r.01.0.mca");
            auto proto = chunk({32, 0}, {block("minecraft:air")});
            proto.set("DataVersion", Tag::int_(selected.data_version));
            for (auto status : {Tag::string("minecraft:initialize_light"), Tag::string("unknown"), Tag::int_(2)}) {
                proto.set("Status", std::move(status));
                write(dir / "region/r.1.0.mca", region({{{32, 0}, proto}}));
                require(!anvil::import_world(dir, selected), "incomplete terrain is not absent");
                const auto sub = anvil::import_world(dir, selected, {.unsupported = anvil::Unsupported::substitute});
                require(sub && sub->report.entities == 0 && sub->report.unsupported.at("entity outside the imported chunks") == 1,
                        "explicit substitution reports the omitted entity");
            }
            proto.set("DataVersion", Tag::int_(selected.data_version - 1));
            write(dir / "region/r.1.0.mca", region({{{32, 0}, proto}}));
            const auto older = anvil::import_world(dir, selected, {.unsupported = anvil::Unsupported::substitute});
            require(older && older->report.entities == 0 && older->report.unsupported.size() == 2,
                    "skipped versions still occupy the terrain slot");
        }
    });

    suite.run("Anvil border reports skipped terrain and contents and counts all full chunks", [&] {
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_simulation(version);
            const auto dv = selected.data_version;
            const auto dir = root / "border" / version;
            write(dir / "level.dat", gzip_bytes(named(level_dat(dv))));
            const auto add = [&](ChunkPos pos, bool extra) {
                auto tag = chunk(pos, {block("minecraft:air")});
                tag.set("DataVersion", Tag::int_(dv));
                if (extra) {
                    auto entry = Tag::compound();
                    entry.set("x", Tag::int_(world_border));
                    entry.set("y", Tag::int_(0));
                    entry.set("z", Tag::int_(0));
                    entry.set("id", Tag::string("minecraft:chest"));
                    entry.set("i", Tag::string("minecraft:water"));
                    entry.set("t", Tag::int_(1));
                    auto list = Tag::list(TagType::compound);
                    list.push(std::move(entry));
                    for (auto key : {"block_entities", "block_ticks", "fluid_ticks"}) tag.set(key, list);
                }
                write(dir / "region" / std::format("r.{}.{}.mca", pos.x >> 5, pos.z >> 5), region({{pos, std::move(tag)}}));
            };
            add({0, 0}, false);
            add({world_border / 16, 0}, true);
            add({0, -world_border / 16 - 1}, false);
            const auto rejected = anvil::import_world(dir, selected);
            require(!rejected && rejected.error().contains("full chunk outside the world (2)"), "strict import reports both columns");
            const auto keep = anvil::import_world(dir, selected, {.unsupported = anvil::Unsupported::substitute, .max_chunks = 3});
            require(keep && keep->report.chunks == 1 && keep->state.overworld().chunks.size() == 1 &&
                    keep->state.overworld().chunks[0].pos == ChunkPos{} && keep->state.overworld().ticks.empty() &&
                    keep->state.overworld().block_entities.empty(), "keep only the in-world column");
            const auto& skipped = keep->report.unsupported;
            require(skipped.size() == 4 && skipped.at("full chunk outside the world") == 2 &&
                    skipped.at("block entity in a skipped chunk") == 1 && skipped.at("scheduled block tick in a skipped chunk") == 1 &&
                    skipped.at("scheduled fluid tick in a skipped chunk") == 1, "report each affected kind");
            for (auto policy : {anvil::Unsupported::reject, anvil::Unsupported::substitute}) {
                const auto limited = anvil::import_world(dir, selected, {.unsupported = policy, .max_chunks = 2});
                require(!limited && limited.error().contains("more than 2 chunks"), "skipped chunks count toward the limit");
            }
        }
    });

    suite.run("Anvil border retains an item exactly on both negative endpoints", [&] {
        constexpr ChunkPos corner{-world_border / 16, -world_border / 16};
        const auto name = std::format("r.{}.{}.mca", corner.x >> 5, corner.z >> 5);
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_simulation(version);
            const auto dir = root / "corner" / version;
            write(dir / "level.dat", gzip_bytes(named(level_dat(selected.data_version))));
            auto column = chunk(corner, {block("minecraft:air")});
            column.set("DataVersion", Tag::int_(selected.data_version));
            write(dir / "region" / name, region({{corner, std::move(column)}}));
            const auto set_item = [&](Vec3 pos) {
                auto drop = Tag::compound(), stack = Tag::compound();
                stack.set("id", Tag::string("minecraft:stone"));
                stack.set("count", Tag::int_(1));
                drop.set("id", Tag::string("minecraft:item"));
                drop.set("Item", std::move(stack));
                auto coordinates = Tag::list(TagType::double_);
                for (auto value : {pos.x, pos.y, pos.z}) coordinates.push(Tag::double_(value));
                drop.set("Pos", std::move(coordinates));
                auto list = Tag::list(TagType::compound);
                list.push(std::move(drop));
                auto entities = Tag::compound();
                entities.set("DataVersion", Tag::int_(selected.data_version));
                entities.set("Position", Tag::int_array({corner.x, corner.z}));
                entities.set("Entities", std::move(list));
                write(dir / "entities" / name, region({{corner, std::move(entities)}}));
            };
            constexpr Vec3 legal{-world_border, 1, -world_border};
            set_item(legal);
            const auto first = anvil::import_world(dir, selected);
            require(first && first->report.entities == 1 && first->state.overworld().entities.front().position == legal, "legal item");
            const auto target = dir / "round-trip";
            require(anvil::export_world(first->state, selected, target).has_value(), "export lower bound");
            const auto again = anvil::import_world(target, selected);
            require(again && again->report.entities == 1 && again->state.overworld().entities.front().position == legal, "round trip");

            constexpr auto nan = std::numeric_limits<double>::quiet_NaN();
            constexpr auto inf = std::numeric_limits<double>::infinity();
            const auto bad = dir / "invalid";
            for (const Vec3 pos : {Vec3{world_border, 1, 0}, Vec3{0, 1, world_border}, Vec3{-world_border - 0.2, 1, 0},
                                   Vec3{0, 1, -world_border - 0.2}, Vec3{nan, 1, 0}, Vec3{0, inf, 0}, Vec3{0, 1, -inf}}) {
                set_item(pos);
                require(!anvil::import_world(dir, selected), "outside or non-finite position");
                const auto drop = anvil::import_world(dir, selected, {.unsupported = anvil::Unsupported::substitute});
                require(drop && drop->report.unsupported.size() == 1 && drop->report.entities == 0, "report the omission");
                auto state = first->state;
                state.level(DimensionId::overworld).entities.front().position = pos;
                require(!anvil::export_world(state, selected, bad) && !fs::exists(bad) && !fs::exists(bad.string() + ".partial"),
                        "check the position before locating the entity's chunk");
            }
        }
    });

    suite.run("Anvil fixed biome export covers every section of a full column", [&] {
        for (auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_simulation(version);
            circuit::gameplay::WorldDump state;
            state.level(circuit::contracts::DimensionId::overworld).chunks.push_back(
                {.pos = {0, 0}, .level = circuit::gameplay::ChunkLevel::unloaded});
            const circuit::gameplay::FlatLayers layers{{"minecraft:stone", 4}};
            for (auto path : {"plains", "desert", "forest"}) {
                const auto name = std::string("minecraft:") + path;
                const auto dir = root / "fixed-export" / version / path;
                const auto saved = anvil::export_world(state, selected, dir, {.flat_layers = layers, .flat_biome = name});
                require(saved && saved->chunks == 1, "export empty but generated terrain");
                const auto actual = anvil::import_world(dir, selected, {.read_flat_biome = true});
                require(actual && actual->report.chunks == 1 && actual->report.blocks == 0 &&
                        actual->report.flat_layers == layers && actual->report.flat_biome == name,
                        "all saved air sections agree with the generator");
            }
        }
    });

    suite.run("Anvil fixed biome import checks heights and palettes before skipping sections without blocks", [&] {
        for (auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_simulation(version);
            const auto dir = root / "fixed-sections" / version;
            const auto saved = anvil::export_world({}, selected, dir, {.flat_layers = {{"minecraft:stone", 4}},
                                                                      .flat_biome = "minecraft:desert"});
            require(saved.has_value(), "write fixed biome metadata");
            const auto file = dir / "region/r.0.0.mca";
            const auto palette = [](std::string name = "minecraft:desert") {
                auto biomes = Tag::compound();
                biomes.set("palette", Tag::list(TagType::string)).push(Tag::string(std::move(name)));
                return biomes;
            };
            const auto section = [](std::int8_t y, Tag biomes = {}) {
                auto entry = Tag::compound();
                entry.set("Y", Tag::byte(y));
                if (biomes.type() != TagType::end) entry.set("biomes", std::move(biomes));
                return entry;
            };
            const auto sections = [&](Tag highest) {
                auto list = Tag::list(TagType::compound);
                list.push(std::move(highest));
                for (std::int8_t y = 18; y >= -4; --y) list.push(section(y, palette()));
                return list;
            };
            const auto terrain = [&](Tag list) {
                auto column = chunk({}, {block("minecraft:air")});
                column.set("DataVersion", Tag::int_(selected.data_version));
                column.set("sections", std::move(list));
                return column;
            };
            auto light = section(20);
            light.set("SkyLight", Tag::byte_array(std::vector<std::int8_t>(2048)));
            auto valid = sections(section(19, palette()));
            valid.push(light);
            write(file, region({{{0, 0}, terrain(valid)}}));
            const auto result = anvil::import_world(dir, selected, {.read_flat_biome = true});
            require(result && result->report.chunks == 1 && result->report.flat_biome == "minecraft:desert",
                    "section order is immaterial and light can extend beyond the world height");

            const auto reject = [&] {
                require(!anvil::import_world(dir, selected, {.read_flat_biome = true}),
                        "a fixed biome must describe every section exactly once");
                const auto loose = anvil::import_world(dir, selected,
                                                       {.unsupported = anvil::Unsupported::substitute, .read_flat_biome = true});
                require(loose && (loose->report.unsupported.contains("biomes of a chunk") ||
                                  loose->report.unsupported.contains("damaged chunk")),
                        "the column keeps the fixed biome and is named" + (loose ? losses_of(loose->report) : loose.error()));
            };
            const auto invalid = [&](Tag list) {
                write(file, region({{{0, 0}, terrain(std::move(list))}}));
                reject();
            };
            invalid(Tag::list(TagType::compound));
            invalid(sections(light)); // Y = 19 missing despite 24 entries
            invalid(sections(section(18, palette())));
            invalid(sections(section(21, palette())));
            invalid(sections(Tag::compound()));
            invalid(sections(section(19)));
            invalid(sections(section(19, Tag::string("minecraft:desert"))));
            invalid(sections(section(19, palette("minecraft:plains"))));
            auto wrong_height = section(19, palette());
            wrong_height.set("Y", Tag::int_(19));
            invalid(sections(wrong_height));
            auto malformed = palette();
            malformed.set("palette", Tag::list(TagType::int_)).push(Tag::int_(0));
            invalid(sections(section(19, malformed)));
            auto multiple = palette();
            auto& names = multiple.set("palette", Tag::list(TagType::string));
            names.push(Tag::string("minecraft:desert"));
            names.push(Tag::string("minecraft:desert"));
            invalid(sections(section(19, multiple)));
            auto packed = palette();
            packed.set("data", Tag::long_array({0}));
            invalid(sections(section(19, packed)));
            auto bad_light = section(-5);
            bad_light.set("BlockLight", Tag::byte_array({1}));
            auto malformed_light = valid;
            malformed_light.push(std::move(bad_light));
            invalid(malformed_light);
            valid.push(section(-5, palette()));
            invalid(valid);

            // Construct a repeated NBT key on the wire. Tag::set replaces it in memory.
            auto repeated = section(19, palette("minecraft:plains"));
            repeated.set("biomex", palette());
            auto bytes = region({{{0, 0}, terrain(sections(repeated))}}, 3);
            constexpr std::string_view key = "biomex";
            const auto match = std::ranges::search(bytes, std::as_bytes(std::span{key}));
            require(!match.empty(), "find the temporary NBT key");
            match.back() = std::byte{'s'};
            write(file, bytes);
            reject();
            const auto legacy = anvil::import_world(dir, selected);
            require(legacy && legacy->report.chunks == 1 && legacy->report.flat_layers.empty(),
                    "legacy import still keeps saved terrain and omits the non-plains generator");
        }
    });

    const std::array<std::byte, 1> truncated{std::byte{0}};
    suite.run("Anvil grammar validates both region axes before range checks and preserves aliases", [&] {
        for (const auto area : {"region", "entities"}) {
            const auto dir = hand_made_world(root / "region-names" / area, {});
            const auto files = dir / area;
            for (const auto name : {"r.mca", "r..0.mca", "r.0.-.mca", "r.+1.2.mca", "r.1.2.mca.bak", "r.1.2.MCA",
                                    "r.1.2.3.mca", "r.67108864.x.mca", "r.0.67108864x.mca", "r.0.- 3.mca"})
                write(files / name, truncated);
            require(anvil::import_world(dir, bundle()).has_value(), "ignore a malformed name even with an overflowing prefix");
            for (const auto name : {"r.-67108864.67108863.mca", "r.0007.-00.mca"}) {
                write(files / name, truncated);
                const auto result = anvil::import_world(dir, bundle());
                require(!result && result.error().contains("cut within its header"), "read every syntactically valid region");
                fs::remove(files / name);
            }
            for (const auto& axis : {std::string("67108864"), std::string("-67108865"), std::string(200, '9')}) {
                const auto name = "r.0." + axis + ".mca";
                write(files / name, truncated);
                const auto result = anvil::import_world(dir, bundle(), {.unsupported = anvil::Unsupported::substitute});
                require(!result && result.error().contains(name + ": region coordinate outside"), "bad address before region I/O");
                fs::remove(files / name);
            }
            write(files / "r.0.0.mca", region({}));
            write(files / "r.-0.00.mca", region({}));
            const auto duplicate = anvil::import_world(dir, bundle());
            require(!duplicate && duplicate.error().contains("duplicate region coordinates"), "signed and padded zero alias the origin");
        }
    });

    suite.run("Anvil grammar distinguishes map id overflow from ignored files", [&] {
        const auto dir = hand_made_world(root / "map-names", {});
        auto data = Tag::compound(), map = Tag::compound();
        data.set("dimension", Tag::string("minecraft:overworld"));
        data.set("xCenter", Tag::int_(1));
        data.set("zCenter", Tag::int_(-3));
        map.set("data", std::move(data));
        map.set("DataVersion", Tag::int_(bundle().data_version));
        const auto bytes = gzip_bytes(named(map));
        write(dir / "data/map_0.dat", bytes);
        write(dir / "data/map_2147483647.dat", bytes);
        for (const auto name : {"map_.dat", "map_00.dat", "map_-0.dat", "map_+1.dat", "map_ 1.dat", "map_01.dat",
                                "map_10000000000.dat", "map_2147483648x.dat", "map_1.dat.tmp", "map_2.DAT"})
            write(dir / "data" / name, truncated);
        fs::create_directory(dir / "data/map_9000000000.dat");
        const auto good = anvil::import_world(dir, bundle());
        require(good && good->state.maps.size() == 2 && good->state.maps[0].id == 0 &&
                good->state.maps[1].id == INT32_MAX && good->state.last_map_id == INT32_MAX, "only canonical map names");
        for (const auto name : {"map_2147483648.dat", "map_9999999999.dat"}) {
            write(dir / "data" / name, truncated);
            for (const auto policy : {anvil::Unsupported::reject, anvil::Unsupported::substitute}) {
                const auto result = anvil::import_world(dir, bundle(), {.unsupported = policy});
                const auto text = std::format("data/{}: unreadable file (invalid map id)", name);
                if (policy == anvil::Unsupported::reject)
                    require(!result && result.error().contains(text), "fail before reading the map");
                else require(result && result->state.maps.size() == 2 && result->report.losses.size() == 1 &&
                             anvil::loss_text(result->report.losses[0]) == text, "name the file and keep the other maps");
            }
            fs::remove(dir / "data" / name);
        }
    });

    suite.run("Anvil grammar checks sequence identifiers after accounting for the default namespace", [&] {
        const auto dir = hand_made_world(root / "sequence-keys", {{{0, 0}, chunk({0, 0}, {block("minecraft:air")})}});
        const auto put = [&](std::initializer_list<std::string> keys) {
            auto list = Tag::compound(), data = Tag::compound(), tag = Tag::compound();
            std::int64_t n = 0;
            for (const auto& key : keys) {
                auto entry = Tag::compound();
                entry.set("source", Tag::long_array({++n, 2}));
                list.set(key, std::move(entry));
            }
            data.set("sequences", std::move(list));
            tag.set("data", std::move(data));
            tag.set("DataVersion", Tag::int_(bundle().data_version));
            write(dir / "data/random_sequences.dat", gzip_bytes(named(tag)));
        };
        // Both official servers save names beyond 256 characters (storage/long_names).
        const auto path = std::string(300, 'a'), qualified = "a:" + std::string(circuit::protocol::max_string_units - 2, 'z');
        put({"a.b_c-1:foo/bar", qualified, path, "blocks/stone", "minecraft:blocks/stone"});
        const auto strict = anvil::import_world(dir, bundle());
        require(!strict && strict.error().contains("minecraft:blocks/stone"), "conflicting aliases require explicit substitution");
        const auto good = anvil::import_world(dir, bundle(), {.unsupported = anvil::Unsupported::substitute});
        require(good.has_value(), good ? "" : good.error());
        require(good->report.unsupported.size() == 1 && good->report.unsupported.begin()->first.contains("minecraft:blocks/stone"),
                "report the affected sequence");
        const auto& keys = good->state.overworld().sequences;
        require(keys.size() == 4 && keys[0].first == "a.b_c-1:foo/bar" && keys[1].first == qualified &&
                keys[2].first == "minecraft:" + path && keys[3].first == "minecraft:blocks/stone" &&
                keys[3].second == circuit::gameplay::RandomSequence{5, 2}, "normalize and replace aliases in file order");
        for (const auto& key : std::vector<std::string>{"", ":path", "ns:", "x:y:z", "ns/a:b", "ns:UP", "a b", "aé",
                                                        qualified + "z"}) {
            put({key});
            const auto result = anvil::import_world(dir, bundle(), {.unsupported = anvil::Unsupported::substitute});
            require(!anvil::import_world(dir, bundle()) && result && result->state.overworld().sequences.empty() &&
                    result->report.losses.size() == 1 && result->report.losses[0].detail.contains("invalid sequence id"),
                    "a malformed id costs the file");
        }
    });

    suite.run("Anvil grammar retains tick targets, rejection counts and scheduling order", [&] {
        const auto tick = [](std::string name, int x, int y) {
            auto t = Tag::compound();
            t.set("i", Tag::string(std::move(name)));
            t.set("x", Tag::int_(x));
            t.set("y", Tag::int_(y));
            t.set("z", Tag::int_(0));
            t.set("t", Tag::int_(2));
            return t;
        };
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_simulation(version);
            auto column = chunk({0, 0}, {block("minecraft:gravel")});
            column.set("DataVersion", Tag::int_(selected.data_version));
            auto blocks = Tag::list(TagType::compound), fluids = Tag::list(TagType::compound);
            for (auto name : {"example:unknown", "minecraft:dirt", "minecraft:sand", "minecraft:gravel", "minecraft:gravel"})
                blocks.push(tick(name, 0, 0));
            blocks.push(tick("minecraft:stone", 1, 0));
            blocks.push(tick("minecraft:gravel", 2, 24));
            fluids.push(tick("minecraft:flowing_water", 0, 0));
            column.set("block_ticks", std::move(blocks));
            column.set("fluid_ticks", std::move(fluids));
            const auto dir = hand_made_world(root / "tick-types" / version, {{{0, 0}, column}}, level_dat(selected.data_version));
            const auto rejected = anvil::import_world(dir, selected);
            require(!rejected && rejected.error().contains("scheduled tick of example:unknown"), "unknown scheduled block");
            const auto result = anvil::import_world(dir, selected, {.unsupported = anvil::Unsupported::substitute});
            require(result.has_value(), result ? "" : result.error());
            const auto& bad = result->report.unsupported;
            require(bad.size() == 3 && bad.at("scheduled tick of example:unknown") == 1 &&
                    bad.at("scheduled tick of minecraft:dirt") == 1 && bad.at("stale scheduled tick of minecraft:sand") == 1,
                    "unknown, unscheduled and stale targets have distinct reports");
            const auto& level = result->state.overworld();
            const std::vector<WorldDump::PendingTick> expected{
                {TickList::block, {{0, 0, 0}, BlockType::other, 102, 0, 0}},
                {TickList::block, {{1, 0, 0}, BlockType::stone, 102, 0, 2}},
                {TickList::block, {{2, 24, 0}, BlockType::other, 102, 0, 3}},
                {TickList::fluid, {{0, 0, 0}, BlockType::water, 102, 0, 4}}};
            require(level.ticks == expected && level.next_suborder == 5 && result->report.scheduled_ticks == 4,
                    "retain the duplicate's suborder gap, an inert tick after removal and the separate fluid tick");
        }
    });

    suite.run("Anvil border rejects region names that cannot address signed chunk coordinates", [&] {
        for (const auto pos : {"134217728.0", "0.-134217728", "2147483648.0", "0.-2147483649"}) {
            const auto dir = hand_made_world(root / pos, {});
            write(dir / "region" / std::format("r.{}.mca", pos), region({{{0, 0}, chunk({}, {block("minecraft:air")})}}));
            for (auto policy : {anvil::Unsupported::reject, anvil::Unsupported::substitute}) {
                const auto read_world = anvil::import_world(dir, bundle(), {.unsupported = policy});
                require(!read_world && read_world.error().contains("region coordinate"), "reject before multiplying or narrowing");
            }
        }
    });

    suite.run("Anvil border checks extreme full columns before block coordinate conversion", [&] {
        for (const ChunkPos pos : {ChunkPos{INT32_MIN, 0}, ChunkPos{0, INT32_MAX}}) {
            const auto dir = hand_made_world(root / std::format("extreme-{}", pos.x), {});
            write(dir / "region" / std::format("r.{}.{}.mca", pos.x >> 5, pos.z >> 5),
                  region({{pos, chunk(pos, {block("minecraft:stone")})}}));
            const auto dropped = anvil::import_world(dir, bundle(), {.unsupported = anvil::Unsupported::substitute});
            require(dropped && dropped->report.chunks == 0 && dropped->report.blocks == 0 &&
                    dropped->report.unsupported.at("full chunk outside the world") == 1, "skip all cells of an inaccessible column");
            WorldDump state;
            state.level(DimensionId::overworld).chunks.push_back({.pos = pos});
            require(!anvil::export_world(state, bundle(), dir / "bad") && !fs::exists(dir / "bad.partial"), "reject before writing");
        }
    });

    suite.run("Anvil border rejects block entities and ticks with wrapped Long coordinates", [&] {
        for (const auto key : {"block_entities", "block_ticks", "fluid_ticks"})
            for (const auto axis : {"x", "y", "z"}) {
                auto column = chunk({}, {block("minecraft:chest")});
                auto record = Tag::compound();
                for (auto field : {"x", "y", "z"}) record.set(field, Tag::int_(0));
                record.set(axis, Tag::long_(4294967296));
                record.set("t", Tag::int_(1));
                record.set("i", Tag::string("minecraft:water"));
                record.set("id", Tag::string("minecraft:chest"));
                auto list = Tag::list(TagType::compound);
                list.push(std::move(record));
                column.set(key, std::move(list));
                const auto dir = hand_made_world(root / "wide", {{{0, 0}, std::move(column)}});
                for (auto policy : {anvil::Unsupported::reject, anvil::Unsupported::substitute}) {
                    const auto bad = anvil::import_world(dir, bundle(), {.unsupported = policy});
                    if (policy == anvil::Unsupported::reject)
                        require(!bad && bad.error().contains("position"), "never wrap a wide coordinate into an existing column");
                    else require(bad && losses_of(bad->report).contains("position") &&
                                 bad->report.scheduled_ticks == 0 && bad->report.block_entities == 0, "name the record and leave it out" + (bad ? losses_of(bad->report) : bad.error()));
                }
            }
    });

    suite.run("Anvil forced chunks use the original per-version tags without generating terrain", [&] {
        const std::vector<ChunkPos> expected{{-32, 32}, {63, -65}, {64, -65}};
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_simulation(version);
            const auto dv = selected.data_version;
            const auto source = hand_made_world(root / version / "forced", {}, level_dat(dv));
            const auto input = gzip_bytes(named(saved_forced_chunks(dv, true)));
            const auto file = fs::path("data") / "chunks.dat";
            write(source / file, input);
            const auto imported = anvil::import_world(source, selected, {.max_chunks = 3});
            require(imported && imported->report.forced_chunks == expected && imported->report.unsupported.empty() &&
                        imported->report.chunks == 0 && imported->state.overworld().chunks.empty() && imported->state.tickets.empty(),
                    "read and sort the saved selection separately from the runtime");
            require(read(source / file) == input, "unchanged source");
            const auto target = root / version / "forced-out";
            const auto saved = anvil::export_world(imported->state, selected, target, {.forced_chunks = imported->report.forced_chunks});
            require(saved && saved->chunks == 0 && fs::exists(target / file), "export the selection before loading any chunks");
            const auto raw = gunzip_bytes(read(target / file));
            circuit::protocol::Reader reader(raw);
            std::string name;
            const auto tag = nbt::read_named(reader, name);
            require(tag && name.empty() && !reader.remaining() && nbt::canonical(*tag) == nbt::canonical(saved_forced_chunks(dv)),
                    "native tag types, signed coordinates and canonical order");
            for (auto policy : {anvil::Unsupported::reject, anvil::Unsupported::substitute}) {
                const auto limited = anvil::import_world(source, selected, {.unsupported = policy, .max_chunks = 2});
                require(!limited && limited.error().contains("chunks.dat"), "the ticket count has its own chunk limit");
            }
        }
    });

    suite.run("Anvil forced chunks omit empty selections and ignore unclassified runtime tickets", [&] {
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_simulation(version);
            const auto dv = selected.data_version;
            const auto target = root / version / "no-forced";
            WorldDump state;
            state.tickets.push_back({1000, {5, 7}, 0, TicketType::forced, 31});
            const auto file = target / "data" / "chunks.dat";
            require(anvil::export_world(state, selected, target) && !fs::exists(file), "export requires an explicit selection");
            const auto missing = anvil::import_world(target, selected);
            require(missing && missing->report.forced_chunks.empty(), "absent file");
            write(file, gzip_bytes(named(chunks_dat(dv, dv == 4189 ? Tag::long_array({}) : Tag{}))));
            const auto empty = anvil::import_world(target, selected);
            require(empty && empty->report.forced_chunks.empty(), "empty native record");
            const auto other = dv == 4189 ? 4440 : 4188;
            write(file, gzip_bytes(named(saved_forced_chunks(other))));
            const auto wrong = anvil::import_world(target, selected);
            require(!wrong && wrong.error().contains(std::format("DataVersion {}", other)), "foreign saved data");
            const auto drop = anvil::import_world(target, selected, {.unsupported = anvil::Unsupported::substitute});
            require(drop && drop->report.forced_chunks.empty() && drop->report.unsupported.size() == 1, "report the omitted file");
        }
    });

    suite.run("Anvil forced chunks reject malformed and duplicate entries under either policy", [&] {
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_simulation(version);
            const auto dv = selected.data_version;
            const auto source = hand_made_world(root / version / "bad-forced", {}, level_dat(dv));
            const auto reject = [&](Tag record) {
                write(source / "data" / "chunks.dat", gzip_bytes(named(record)));
                for (auto policy : {anvil::Unsupported::reject, anvil::Unsupported::substitute}) {
                    const auto result = anvil::import_world(source, selected, {.unsupported = policy});
                    if (policy == anvil::Unsupported::reject)
                        require(!result && result.error().contains("chunks.dat"), "reject malformed forced chunk data");
                    else require(result && result->report.forced_chunks.empty() && result->report.unsupported.size() == 1 &&
                                 result->report.losses[0].place == "data/chunks.dat", "name the file and force nothing");
                }
            };
            auto wrong = saved_forced_chunks(dv == 4189 ? 4440 : 4189);
            wrong.set("DataVersion", Tag::int_(dv));
            reject(wrong);
            reject(chunks_dat(dv, Tag::int_array({0, 0})));
            if (dv == 4189) {
                reject(chunks_dat(dv, Tag::long_array({0, 1, 0})));
                reject(chunks_dat(dv, Tag::long_array({INT32_MIN})));
            } else {
                const auto entry = forced_ticket({0, 1});
                reject(chunks_dat(dv, ticket_list({entry, entry})));
                reject(chunks_dat(dv, ticket_list({forced_ticket({0, INT32_MAX})})));
                for (const auto& [key, invalid] : std::vector<std::pair<std::string, Tag>>{
                         {"chunk_pos", Tag::int_array({1})}, {"chunk_pos", Tag::long_array({1, 2})},
                         {"level", Tag::byte(31)}, {"type", Tag::int_(0)}}) {
                    auto bad = entry;
                    bad.set(key, invalid);
                    reject(chunks_dat(dv, ticket_list({bad})));
                }
            }
        }
    });

    suite.run("Anvil forced chunks keep other dimensions separate even without region files", [&] {
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_simulation(version);
            const auto dv = selected.data_version;
            const auto source = hand_made_world(root / version / "other-level", {}, level_dat(dv));
            const auto nether = source / "DIM-1" / "data" / "chunks.dat";
            const auto end = source / "DIM1" / "data" / "chunks.dat";
            write(nether, gzip_bytes(named(chunks_dat(dv, dv == 4189 ? Tag::long_array({}) : Tag{}))));
            const auto empty = anvil::import_world(source, selected);
            require(empty && empty->report.forced_chunks.empty(), "an empty selection has no effect");
            for (const auto& path : {nether, end}) write(path, gzip_bytes(named(saved_forced_chunks(dv))));
            const auto strict = anvil::import_world(source, selected);
            require(!strict && strict.error().contains("minecraft:the_end") && strict.error().contains("minecraft:the_nether"),
                    "report both dimensions");
            const auto drop = anvil::import_world(source, selected, {.unsupported = anvil::Unsupported::substitute});
            require(drop && drop->report.unsupported.size() == 2 && drop->report.forced_chunks.empty(), "no overworld tickets");
        }
    });

    suite.run("Anvil counts extra dimensions with entity regions even when there is no terrain", [&] {
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_simulation(version);
            const auto dv = selected.data_version;
            const auto source = hand_made_world(root / "other-entities" / version, {}, level_dat(dv));
            const auto end = source / "DIM1";
            const auto nether = source / "DIM-1";
            for (const auto& dir : {end, nether}) {
                write(dir / "region" / "r.0.0.mca", {});
                write(dir / "entities" / "r.0.0.mca", {});
                write(dir / "entities" / "r.0.0.mca.bak", region({}));
            }
            require(anvil::import_world(source, selected).has_value(), "empty placeholders and backups have no effect");
            const auto check = [&](bool both) {
                const auto rejected = anvil::import_world(source, selected);
                require(!rejected && rejected.error().contains("minecraft:the_end") &&
                        rejected.error().contains("minecraft:the_nether") == both, "identify each dimension");
                const auto drop = anvil::import_world(source, selected, {.unsupported = anvil::Unsupported::substitute});
                require(drop && !drop->report.chunks && !drop->report.entities && drop->report.forced_chunks.empty(),
                        "substitution does not add overworld data");
                const auto& lost = drop->report.unsupported;
                require(lost.size() == (both ? 2u : 1u) && lost.at("dimension minecraft:the_end") == 1 &&
                        (!both || lost.at("dimension minecraft:the_nether") == 1), "one report per omitted dimension");
            };
            write_drop(end / "entities" / "r.0.0.mca", selected, stone_drop(1.5), {}, {});
            check(false);
            write_drop(nether / "entities" / "r.0.0.mca", selected, stone_drop(1.5), {}, {});
            check(true);
            for (const auto& dir : {end, nether}) {
                write(dir / "region" / "r.0.0.mca", region({}));
                write(dir / "data" / "chunks.dat", gzip_bytes(named(saved_forced_chunks(dv))));
            }
            check(true);
        }
    });

    suite.run("Anvil reports an extra point-of-interest region once per dimension without requiring terrain", [&] {
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_simulation(version);
            const auto dv = selected.data_version;
            const auto source = hand_made_world(root / "other-poi" / version, {}, level_dat(dv));
            const auto end = source / "DIM1";
            const auto nether = source / "DIM-1";
            auto section = Tag::compound();
            section.set("DataVersion", Tag::int_(dv));
            section.set("Sections", Tag::compound());
            const auto one = region({{{}, section}});
            for (const auto& dir : {end, nether}) {
                write(dir / "poi" / "r.0.0.mca", {});
                write(dir / "poi" / "r.0.0.mca.bak", one);
            }
            require(anvil::import_world(source, selected).has_value(), "empty POI files and backups are harmless");
            const auto check = [&](bool both) {
                const auto rejected = anvil::import_world(source, selected);
                require(!rejected && rejected.error().contains("minecraft:the_nether") &&
                        rejected.error().contains("minecraft:the_end") == both, "report POI-only dimensions");
                const auto drop = anvil::import_world(source, selected, {.unsupported = anvil::Unsupported::substitute});
                require(drop && !drop->report.chunks && !drop->report.entities && drop->report.forced_chunks.empty(),
                        "no overworld data from other dimensions");
                const auto& lost = drop->report.unsupported;
                require(lost.size() == (both ? 2u : 1u) && lost.at("dimension minecraft:the_nether") == 1 &&
                        (!both || lost.at("dimension minecraft:the_end") == 1), "count each affected dimension once");
            };
            write(nether / "poi" / "r.0.0.mca", one);
            write(nether / "poi" / "r.-1.1.mca", one);
            check(false);
            write(end / "poi" / "r.0.0.mca", one);
            check(true);
            for (const auto& dir : {nether, end}) {
                write_drop(dir / "entities" / "r.0.0.mca", selected, stone_drop(1.5), {}, {});
                write(dir / "region" / "r.0.0.mca", region({}));
                write(dir / "data" / "chunks.dat", gzip_bytes(named(saved_forced_chunks(dv))));
            }
            check(true);
        }
    });

    suite.run("Anvil cannot substitute unreadable extra regions even after finding a forced ticket", [&] {
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_simulation(version);
            const auto dv = selected.data_version;
            for (const auto* area : {"region", "entities", "poi"}) {
                const auto source = hand_made_world(root / "bad-extra" / version / area, {}, level_dat(dv));
                const auto dir = source / "DIM1";
                write(dir / "data" / "chunks.dat", gzip_bytes(named(saved_forced_chunks(dv))));
                const auto refused = [&](std::string_view path) {
                    for (auto policy : {anvil::Unsupported::reject, anvil::Unsupported::substitute}) {
                        const auto result = anvil::import_world(source, selected, {.unsupported = policy});
                        require(!result && result.error().contains(path), "invalid region paths must fail explicitly");
                    }
                };
                write(dir / area, region({}));
                refused(area);
                fs::remove(dir / area);
                fs::create_directories(dir / area / "r.0.0.mca");
                refused("r.0.0.mca");
                fs::remove(dir / area / "r.0.0.mca");
                const auto link = dir / area / "r.0.0.mca";
                fs::create_symlink("missing", link);
                refused("r.0.0.mca");
                fs::remove(link);
                // A self-referencing link fails the metadata lookup even for privileged readers.
                fs::create_symlink("r.0.0.mca", link);
                refused("r.0.0.mca");
                fs::remove(link);
                write(dir / area / "r.67108864.0.mca", region({}));
                refused("r.67108864.0.mca");
            }
        }
    });

    suite.run("Anvil forced chunks require one complete gzip file containing one NBT record", [&] {
        const auto source = hand_made_world(root / "forced-envelope", {});
        const auto reject = [&](const auto& bytes) {
            write(source / "data" / "chunks.dat", bytes);
            for (auto policy : {anvil::Unsupported::reject, anvil::Unsupported::substitute}) {
                const auto result = anvil::import_world(source, bundle(), {.unsupported = policy});
                if (policy == anvil::Unsupported::reject)
                    require(!result && result.error().contains("chunks.dat"), "reject corrupt saved data");
                else require(result && result->report.forced_chunks.empty() && result->report.unsupported.size() == 1 &&
                             result->report.losses[0].place == "data/chunks.dat", "name the corrupt file");
            }
        };
        auto raw = named(saved_forced_chunks(4440));
        auto compressed = gzip_bytes(raw);
        compressed.pop_back();
        reject(compressed);
        compressed = gzip_bytes(raw);
        compressed.push_back(std::byte{0});
        reject(compressed);
        raw.push_back(std::byte{0});
        reject(gzip_bytes(raw));
    });

    suite.run("Anvil forced chunks distinguish unsupported ticket types, levels and payloads", [&] {
        const auto source = hand_made_world(root / "ticket-kinds", {});
        auto portal = Tag::compound();
        portal.set("type", Tag::string("minecraft:portal"));
        auto weaker = forced_ticket({11, 22});
        weaker.set("level", Tag::int_(32));
        auto temporary = forced_ticket({33, 44});
        temporary.set("lifetime", Tag::long_(50));
        auto list = ticket_list({portal, weaker, forced_ticket({7, -6}), temporary, portal});
        write(source / "data" / "chunks.dat", gzip_bytes(named(chunks_dat(4440, std::move(list)))));
        const auto strict = anvil::import_world(source, bundle());
        require(!strict && strict.error().contains("minecraft:portal") && strict.error().contains("level 32"), "describe the losses");
        const auto drop = anvil::import_world(source, bundle(), {.unsupported = anvil::Unsupported::substitute});
        require(drop && drop->report.forced_chunks == std::vector<ChunkPos>{{7, -6}} && drop->report.unsupported.size() == 3 &&
                    std::ranges::any_of(drop->report.unsupported, [](const auto& item) {
                        return item.first.contains("minecraft:portal") && item.second == 2;
                    }), "count each dropped kind and keep only the regular forced entry");
        require(!anvil::import_world(source, bundle(), {.unsupported = anvil::Unsupported::substitute, .max_chunks = 4}),
                "count unsupported tickets against the limit");
    });

    suite.run("Anvil forced chunks validate both border rings and export order before creating a world", [&] {
        constexpr auto limit = world_border / 16;
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_simulation(version);
            const auto target = root / version / "forced-edge";
            for (const auto& invalid : std::vector<std::vector<ChunkPos>>{
                     {{-limit + 1, 0}}, {{0, limit - 2}}, {{0, 0}, {0, 0}}, {{1, 1}, {1, 0}}, {{0, 5}, {-1, 8}}}) {
                const auto saved = anvil::export_world({}, selected, target, {.forced_chunks = invalid});
                require(!saved && saved.error().contains("chunks.dat") && !fs::exists(target) && !fs::exists(target.string() + ".partial"),
                        "invalid selection leaves no world");
            }
            anvil::ExportOptions large;
            for (int x = 0; x <= 65536; ++x) large.forced_chunks.push_back({x, 0});
            const auto too_many = anvil::export_world({}, selected, target, large);
            require(!too_many && too_many.error().contains("too many") && !fs::exists(target) && !fs::exists(target.string() + ".partial"),
                    "refuse selections too large for default import");
            const std::vector<ChunkPos> edge{{-limit + 2, limit - 3}, {limit - 3, -limit + 2}};
            require(anvil::export_world({}, selected, target, {.forced_chunks = edge}).has_value(), "both rings fit");
            const auto read_back = anvil::import_world(target, selected);
            require(read_back && read_back->report.forced_chunks == edge, "edge preserved");
        }
    });

    suite.run("Anvil follows the selected release in every file and rejects a mixed world", [&] {
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& selected = **BundleRegistry::select_for_simulation(version);
            const bool older = selected.protocol == 769;
            const auto expected = older ? 4189 : 4440;
            const auto& other = **BundleRegistry::select_for_simulation(older ? "java-1.21.8" : "java-1.21.4");
            auto engine = make_engine(selected, 41);
            Admissions admit;
            engine->advance(admit({ticket(1, {0, 0}, 1)}));
            engine->advance(admit({place({1, 0, 1}, blocks::stone()),
                                   SummonEntity{"minecraft:cherry_boat", {6.5, 15, 6.5}, {}, 80, 0}}));
            engine->advance({});
            auto state = engine->dump();
            require(state.overworld().entities.size() == 1, "one vehicle to store");
            state.level(circuit::contracts::DimensionId::overworld).entities.front().fall_distance = 4.25;
            const auto target = root / version;
            const auto saved = anvil::export_world(state, selected, target, {.level_name = version, .seed = 41});
            require(saved.has_value(), saved ? "" : saved.error());
            const auto raw = gunzip_bytes(read(target / "level.dat"));
            circuit::protocol::Reader r(raw);
            std::string name;
            const auto file = nbt::read_named(r, name);
            const auto* level = file ? file->find("Data") : nullptr;
            const auto* release = level ? level->find("Version") : nullptr;
            require(level && level->find("DataVersion") && level->find("DataVersion")->integer() == expected &&
                    release && release->find("Id") && release->find("Id")->integer() == expected &&
                    release->find("Name") && release->find("Name")->text() == selected.game_version,
                    "the metadata names its own format and release");
            const auto back = anvil::import_world(target, selected);
            require(back.has_value(), back ? "" : back.error());
            const auto& columns = back->state.overworld();
            require(back->report.seed == 41 && back->report.blocks == 1 &&
                    columns.entities.size() == 1 && columns.entities.front().fall_distance == 4.25,
                    "chunk and entity use the same version and preserve the fall distance");
            auto restored = restore_engine(selected, 41, back->state);
            restored->advance({});
            // The newer release opens a world of the older one, never the reverse.
            const auto crossed = anvil::import_world(target, other);
            if (older) {
                require(crossed.has_value(), crossed ? "" : crossed.error());
                require(crossed->state.overworld().entities.size() == 1 &&
                        crossed->state.overworld().entities.front().fall_distance == 4.25, "the vehicle keeps its fall");
            } else require(!crossed && crossed.error().contains(std::format("DataVersion {}", expected)), "reject the newer level format");
            auto foreign = chunk({0, 0}, {block("minecraft:air")});
            const int foreign_version = older ? other.data_version : 4188;
            foreign.set("DataVersion", Tag::int_(foreign_version));
            const auto mixed = hand_made_world(root / (std::string(version) + "-mixed"),
                                               {{{0, 0}, std::move(foreign)}}, level_dat(expected));
            const auto wrong_chunk = anvil::import_world(mixed, selected);
            require(!wrong_chunk && wrong_chunk.error().contains(std::format("chunk of DataVersion {}", foreign_version)),
                    "reject a different chunk format even when the level matches");
        }
    });

    suite.run("minecarts and boats round-trip through Anvil", [&] {
        auto engine = make_engine(bundle(), 5);
        Admissions admit;
        engine->advance(admit({ticket(1, {0, 0}, 1)}));
        // Moving south the minecart turns its yaw to -90, which its Rotation keeps.
        engine->advance(admit({place({3, -1, 3}, blocks::stone()), SummonEntity{"minecraft:minecart", {3.5, 0.0, 3.5}, {0.0, 0.0, 0.1}, 80, 0},
                              SummonEntity{"minecraft:cherry_boat", {6.5, 4.0, 6.5}, {0.0, 0.0, 0.0}, 80, 0}}));
        for (int i = 0; i < 3; ++i) engine->advance({});
        const auto state = engine->dump();
        const auto target = root / "vehicles";
        require(anvil::export_world(state, bundle(), target, {.level_name = "vehicles", .seed = 5}).has_value(), "export");
        const auto back = anvil::import_world(target, bundle());
        require(back.has_value(), back ? "" : back.error());
        const auto kept = [](const WorldDump& w) {
            std::vector<std::tuple<int, Vec3, Vec3, int, float>> out;
            for (const auto& e : w.overworld().entities) out.emplace_back(static_cast<int>(e.kind), e.position, e.velocity, e.fields().variant, e.fields().yaw);
            std::ranges::sort(out);
            return out;
        };
        require(kept(state) == kept(back->state) && kept(state).size() == 2, "kinds, positions, velocities, the boat's wood and the yaw");
        require(std::ranges::any_of(state.overworld().entities, [](const auto& e) { return e.kind == circuit::gameplay::EntityKind::minecart && e.minecart().yaw == -90.0f; }),
                "the minecart's yaw");
    });

    suite.run("Anvil sequences survive without terrain and preserve a new level's initial draws", [&] {
        for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
            const auto& b = **BundleRegistry::select_for_simulation(id);
            const auto dir = hand_made_world(root / id / "sparse", {}, level_dat(b.data_version, 0));
            auto data = Tag::compound();
            data.set("salt", Tag::long_(INT32_MIN));
            data.set("include_world_seed", Tag::short_(0));
            const auto put = [&](Tag list) {
                data.set("sequences", std::move(list));
                write(dir / "data/random_sequences.dat", gzip_bytes(named(sequence_file(b.data_version, data))));
                return anvil::import_world(dir, b).value();
            };
            const auto empty = put(Tag::compound());
            require(empty.state.levels.empty() && empty.state.sequence_settings == SequenceSettings{INT32_MIN, false, true},
                    "settings alone need no level");
            auto list = Tag::compound();
            list.set("z", sequence_entry(Tag::long_array({INT64_MIN, 0})));
            list.set("a", sequence_entry(Tag::long_array({0, INT64_MAX})));
            list.set("minecraft:a", sequence_entry(Tag::long_array({0, INT64_MAX})));
            const auto saved = put(list);
            const auto& level = saved.state.overworld();
            require(saved.report.chunks == 0 && saved.report.unsupported.empty() && level.chunks.empty() &&
                    level.presences.empty() && !level.last_active && saved.state.sequence_settings == empty.state.sequence_settings,
                    "the sparse level stays idle");
            require(level.sequences == decltype(level.sequences){{"minecraft:a", RandomSequence{0, INT64_MAX}},
                                                               {"minecraft:z", RandomSequence{1ULL << 63, 0}}},
                    "equal aliases are unambiguous and signed words keep their bits");
            auto first = restore_engine(b, saved.report.seed, saved.state);
            first->advance({});
            const auto idle = first->dump();
            require(idle.overworld().sequences == level.sequences && idle.overworld().chunks.empty(), "idle tick");
            auto resumed = restore_engine(b, saved.report.seed, idle);
            auto control = restore_engine(b, empty.report.seed, empty.state);
            control->advance({});
            for (auto* engine : {resumed.get(), control.get()})
                engine->advance({{1, AddTicket{1, {0, 0}, 0, TicketType::unknown, 33}}});
            auto active = resumed->dump();
            require(active.overworld().chunks.size() == 1 && active.overworld().sequences == level.sequences, "first column");
            active.level(DimensionId::overworld).sequences.clear();
            require(active == control->dump(), "a saved named stream cannot reset unrelated level randomness");

            const auto out = dir.parent_path() / "sparse-export";
            require(anvil::export_world(saved.state, b, out, {.seed = saved.report.seed}).has_value(), "export sparse level");
            require(anvil::import_world(out, b).value().state == saved.state, "reimport sparse level without synthesizing terrain");

            auto terrain = chunk({0, 0}, {block("minecraft:air")});
            terrain.set("DataVersion", Tag::int_(b.data_version));
            const auto status = [&](std::string value) {
                terrain.set("Status", Tag::string(std::move(value)));
                write(dir / "region/r.0.0.mca", region({{{0, 0}, terrain}}));
                return anvil::import_world(dir, b).value().state;
            };
            require(status("minecraft:noise") == saved.state, "incomplete terrain leaves the same sparse level");
            const auto full = status("minecraft:full");
            require(full.overworld().chunks.size() == 1 && full.overworld().sequences == level.sequences &&
                    !full.overworld().random && !full.overworld().random_tick, "keep existing terrain import defaults");
        }
    });

    suite.run("Anvil sequence files distinguish malformed state from unsupported versions", [&] {
        for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
            const auto& b = **BundleRegistry::select_for_simulation(id);
            const auto dir = hand_made_world(root / id / "sequence-errors", {}, level_dat(b.data_version));
            const auto path = dir / "data/random_sequences.dat";
            const auto invalid = [&](const std::vector<std::byte>& bytes) {
                write(path, bytes);
                for (auto policy : {anvil::Unsupported::reject, anvil::Unsupported::substitute}) {
                    const auto result = anvil::import_world(dir, b, {.unsupported = policy});
                    if (policy == anvil::Unsupported::reject)
                        require(!result && result.error().contains("random_sequences.dat"), "malformed sequence file");
                    else require(result && result->state.overworld().sequences.empty() && result->report.losses.size() == 1 &&
                                 result->report.losses[0].place == "data/random_sequences.dat", "the whole file is named");
                }
            };
            auto data = Tag::compound();
            auto list = Tag::compound();
            list.set("one", sequence_entry(Tag::long_array({1, 2})));
            data.set("sequences", list);
            const auto bad_field = [&](std::string key, Tag field) {
                auto bad = data;
                bad.set(std::move(key), std::move(field));
                invalid(gzip_bytes(named(sequence_file(b.data_version, std::move(bad)))));
            };
            bad_field("salt", Tag::long_(std::int64_t{INT32_MAX} + 1));
            bad_field("salt", Tag::long_(std::int64_t{INT32_MIN} - 1));
            bad_field("salt", Tag::double_(1));
            bad_field("include_world_seed", Tag::byte(2));
            bad_field("include_sequence_id", Tag::long_(-1));
            bad_field("include_sequence_id", Tag::string("true"));
            bad_field("sequences", Tag::list(TagType::compound));
            for (const auto& source : {Tag::long_array({0, 0}), Tag::long_array({1, 2, 3}), Tag::int_array({1, 2})}) {
                list.set("other", sequence_entry(source));
                bad_field("sequences", list);
            }

            auto file = sequence_file(b.data_version, data);
            const auto valid = named(file);
            auto compressed = gzip_bytes(valid);
            compressed.push_back(std::byte{0});
            invalid(compressed);
            auto trailing = valid;
            trailing.push_back(std::byte{0});
            invalid(gzip_bytes(trailing));
            // A duplicate root field cannot be built with Tag::set.
            auto repeated = valid;
            repeated.pop_back();
            const auto version = named(sequence_file(b.data_version, Tag::compound()));
            repeated.insert(repeated.end(), version.begin() + 3, version.end());
            invalid(gzip_bytes(repeated));
            file.set("DataVersion", Tag::string("invalid"));
            invalid(gzip_bytes(named(file)));

            const auto other = b.data_version == 4189 ? 4440 : 4188;
            file.set("DataVersion", Tag::int_(other));
            write(path, gzip_bytes(named(file)));
            const auto strict = anvil::import_world(dir, b);
            const auto skipped = anvil::import_world(dir, b, {.unsupported = anvil::Unsupported::substitute});
            require(!strict && strict.error().contains(std::format("DataVersion {}", other)) && skipped &&
                    skipped->report.unsupported.size() == 1 && skipped->state.levels.empty(), "foreign version needs explicit substitution");
        }
    });

    suite.run("random sequences round-trip through Anvil as the official server saves them", [&] {
        // The loot_many skeleton's sequences as the official 1.21.8 server
        // saved them, with the settings' flags absent (true).
        using circuit::gameplay::RandomSequence;
        const std::vector<std::tuple<std::string, std::int64_t, std::int64_t>> saved{
            {"minecraft:blocks/dead_bush", 980453112882939729, 5313872344700270703},
            {"minecraft:blocks/sweet_berry_bush", 4585398311947135046, -4978303496063927502},
            {"minecraft:blocks/short_grass", 2022789406501655404, -468754072450410102}};
        const auto sequences_file = [](const auto& entries, std::optional<std::pair<bool, bool>> flags, std::int32_t salt) {
            auto list = Tag::compound();
            for (const auto& [id, low, high] : entries) {
                auto entry = Tag::compound();
                entry.set("source", Tag::long_array({low, high}));
                list.set(id, std::move(entry));
            }
            auto data = Tag::compound();
            data.set("salt", Tag::int_(salt));
            if (flags) {
                data.set("include_world_seed", Tag::boolean(flags->first));
                data.set("include_sequence_id", Tag::boolean(flags->second));
            }
            data.set("sequences", std::move(list));
            auto root = Tag::compound();
            root.set("data", std::move(data));
            root.set("DataVersion", Tag::int_(anvil::supported_data_version));
            return gzip_bytes(named(root));
        };
        const auto good = chunk({0, 0}, {block("minecraft:air"), block("minecraft:stone")});
        const auto dir = hand_made_world(root / "sequences", {{{0, 0}, good}});
        write(dir / "data" / "random_sequences.dat", sequences_file(saved, std::nullopt, 0));
        const auto in = anvil::import_world(dir, bundle());
        require(in.has_value(), in ? "" : in.error());
        const auto& sequences = in->state.overworld().sequences;
        require(sequences.size() == 3 && sequences[0].first == "minecraft:blocks/dead_bush" && sequences[2].first == "minecraft:blocks/sweet_berry_bush",
                "every sequence, by id");
        require(sequences[1].second == RandomSequence{2022789406501655404ULL, static_cast<std::uint64_t>(-468754072450410102LL)},
                "the grass sequence's state");
        require(in->state.sequence_settings == circuit::gameplay::SequenceSettings{}, "absent flags are true");
        // The engine continues the sequences, and an export writes them as the
        // official server does.
        auto resumed = restore_engine(bundle(), 42, in->state);
        resumed->advance({});
        const auto state = resumed->dump();
        require(state.overworld().sequences == sequences, "the engine keeps the sequences");
        const auto target = root / "sequences-out";
        require(anvil::export_world(state, bundle(), target, {.level_name = "sequences", .seed = 42}).has_value(), "export");
        const auto raw = gunzip_bytes(read(target / "data" / "random_sequences.dat"));
        circuit::protocol::Reader r(raw);
        std::string name;
        const auto file = nbt::read_named(r, name);
        require(file.has_value(), "the exported file is NBT");
        const auto* data = file->find("data");
        require(file->find("DataVersion") && file->find("DataVersion")->integer() == anvil::supported_data_version && data, "DataVersion and data");
        require(data->find("salt") && data->find("salt")->integer() == 0 && !data->find("include_world_seed") && !data->find("include_sequence_id"),
                "the salt, and no flags while they are true");
        const auto* list = data->find("sequences");
        require(list && list->keys().size() == 3, "three sequences");
        for (const auto& [id, low, high] : saved) {
            const auto* entry = list->find(id);
            require(entry && entry->find("source") && entry->find("source")->array() == std::vector<std::int64_t>{low, high},
                    std::format("{}: its saved state", id));
        }
        if (keep) fs::copy(target, fs::path(keep) / target.filename(), fs::copy_options::recursive | fs::copy_options::overwrite_existing);
        const auto back = anvil::import_world(target, bundle());
        require(back.has_value(), back ? "" : back.error());
        const auto diff = describe(kept(state), kept(back->state));
        require(diff.empty(), diff);
        // Settings that are not the defaults survive both ways; ids without a
        // namespace are the game's.
        const auto other = hand_made_world(root / "sequences-salted", {{{0, 0}, good}});
        write(other / "data" / "random_sequences.dat",
              sequences_file(std::vector<std::tuple<std::string, std::int64_t, std::int64_t>>{{"blocks/stone", 1, 2}}, std::pair{false, true}, -7));
        const auto salted = anvil::import_world(other, bundle());
        require(salted.has_value(), salted ? "" : salted.error());
        require(salted->state.sequence_settings == circuit::gameplay::SequenceSettings{-7, false, true}, "the salt and the flags");
        require(salted->state.overworld().sequences.size() == 1 && salted->state.overworld().sequences[0].first == "minecraft:blocks/stone",
                "the namespace");
        const auto salted_out = root / "sequences-salted-out";
        require(anvil::export_world(salted->state, bundle(), salted_out, {.level_name = "salted", .seed = 42}).has_value(), "export");
        if (keep) fs::copy(salted_out, fs::path(keep) / salted_out.filename(), fs::copy_options::recursive | fs::copy_options::overwrite_existing);
        const auto salted_back = anvil::import_world(salted_out, bundle());
        require(salted_back.has_value() && salted_back->state.sequence_settings == salted->state.sequence_settings
                    && salted_back->state.overworld().sequences == salted->state.overworld().sequences,
                "the settings round-trip");
        // Malformed sequences fail the import.
        const auto broken = [&](std::string label, std::vector<std::tuple<std::string, std::int64_t, std::int64_t>> entries, bool short_source) {
            const auto d = hand_made_world(root / ("sequences-" + label), {{{0, 0}, good}});
            auto list = Tag::compound();
            for (const auto& [id, low, high] : entries) {
                auto entry = Tag::compound();
                entry.set("source", short_source ? Tag::long_array({low}) : Tag::long_array({low, high}));
                list.set(id, std::move(entry));
            }
            auto data = Tag::compound();
            data.set("sequences", std::move(list));
            auto root_tag = Tag::compound();
            root_tag.set("data", std::move(data));
            root_tag.set("DataVersion", Tag::int_(anvil::supported_data_version));
            write(d / "data" / "random_sequences.dat", gzip_bytes(named(root_tag)));
            const auto r = anvil::import_world(d, bundle());
            require(!r && r.error().find("random_sequences.dat") != std::string::npos, std::format("{}: {}", label, r ? "imported" : r.error()));
        };
        broken("short", {{"minecraft:blocks/stone", 1, 2}}, true);
        broken("id", {{"Minecraft:Stone", 1, 2}}, false);
    });

    suite.run("unsupported content is rejected or substituted by policy", [&] {
        // Every block state of the target version imports; unknown blocks and
        // invalid properties are unsupported.
        const auto dir = hand_made_world(root / "unsupported",
                                         {{{0, 0}, chunk({0, 0}, {block("minecraft:air"), block("minecraft:dirt", {{"snowy", "true"}}),
                                                                  block("minecraft:bedrock", {{"bogus", "1"}}),
                                                                  block("minecraft:glass_pane", {{"east", "maybe"}}),
                                                                  block("examplemod:gadget"),
                                                                  block("minecraft:lever", {{"face", "floor"}, {"facing", "east"}, {"powered", "true"}})},
                                                          12)}});
        const auto rejected = anvil::import_world(dir, bundle());
        require(!rejected, "rejected by default");
        for (const auto* kind : {"block minecraft:dirt", "block minecraft:bedrock", "block minecraft:glass_pane", "block examplemod:gadget"})
            require(rejected.error().find(kind) != std::string::npos, std::format("names {}: {}", kind, rejected.error()));
        require(rejected.error().find("lever") == std::string::npos, "supported blocks are not listed");
        const auto substituted = anvil::import_world(dir, bundle(), {.unsupported = anvil::Unsupported::substitute});
        require(substituted.has_value(), "substitution succeeds");
        const auto at = [&](std::int32_t i) { return state_at(substituted->state, {i & 15, i >> 8, (i >> 4) & 15}); };
        // As the official servers read them: the block, with the default for a wrong property.
        const auto plain = [](const char* name) {
            const auto type = circuit::gameplay::registry::find_block(bundle().schema.content_release, name).value();
            return BlockState::registered(circuit::gameplay::registry::block(type).default_state);
        };
        require(at(1) == plain("dirt") && at(2) == plain("bedrock") && at(3) == plain("glass_pane") && at(4) == blocks::air() &&
                    at(5) == blocks::lever(true, Direction::east, blocks::LeverFace::floor) && at(7) == plain("dirt"),
                "known blocks kept; an unknown one leaves air");
        require(substituted->report.unsupported.at("block minecraft:dirt") == 2, "counts per kind");
        require(substituted->report.spawn == BlockPos{1, -61, 2} && substituted->report.seed == 42 && substituted->state.time == 100,
                "level data");
    });

    suite.run("item components, block entities and unsupported content", [&] {
        auto c = chunk({0, 0}, {block("minecraft:air"), block("minecraft:chest", {{"facing", "north"}, {"type", "single"}, {"waterlogged", "false"}}),
                                block("minecraft:hopper", {{"enabled", "true"}, {"facing", "down"}}),
                                block("minecraft:oak_sign", {{"rotation", "0"}, {"waterlogged", "false"}})});
        // `damage` -1: a custom name and lore instead of a damage component;
        // -2: enchantments without a synchronized registry in this fixture.
        const auto item = [](std::int8_t slot, std::string id, std::int32_t count, std::optional<std::int32_t> damage = std::nullopt) {
            auto t = Tag::compound();
            t.set("Slot", Tag::byte(slot));
            t.set("id", Tag::string(std::move(id)));
            t.set("count", Tag::int_(count));
            if (damage) {
                auto c = Tag::compound();
                if (*damage == -1) {
                    c.set("minecraft:custom_name", Tag::string("named"));
                    auto lore = Tag::list(TagType::string);
                    lore.push(Tag::string("line"));
                    c.set("minecraft:lore", std::move(lore));
                } else if (*damage == -2) {
                    auto levels = Tag::compound();
                    levels.set("minecraft:sharpness", Tag::int_(3));
                    c.set("minecraft:enchantments", std::move(levels));
                } else {
                    c.set("minecraft:damage", Tag::int_(*damage));
                }
                t.set("components", std::move(c));
            }
            return t;
        };
        auto bes = Tag::list(TagType::compound);
        auto chest = Tag::compound();
        chest.set("id", Tag::string("minecraft:chest"));
        chest.set("x", Tag::int_(1));
        chest.set("y", Tag::int_(0));
        chest.set("z", Tag::int_(0));
        auto items = Tag::list(TagType::compound);
        items.push(item(0, "minecraft:redstone", 64));
        items.push(item(5, "examplemod:gizmo", 3));
        items.push(item(6, "minecraft:stone", 2, -1));
        items.push(item(7, "minecraft:iron_pickaxe", 1, 12)); // a damaged tool is supported
        items.push(item(8, "minecraft:iron_pickaxe", 1, 251)); // effective wear is capped at 250
        items.push(item(9, "minecraft:stone", 1, 1)); // a raw value survives even without durability
        items.push(item(10, "minecraft:diamond_sword", 1, -2));
        items.push(item(13, "minecraft:iron_pickaxe", 1, -3));
        auto mistyped = item(14, "minecraft:stone", 1);
        auto wrong = Tag::compound();
        wrong.set("minecraft:damage", Tag::string("1"));
        mistyped.set("components", std::move(wrong));
        items.push(std::move(mistyped));
        {
            // Components that name registry entries: a trim, banner patterns, a base color.
            auto armor = Tag::compound();
            armor.set("Slot", Tag::byte(11));
            armor.set("id", Tag::string("minecraft:iron_chestplate"));
            armor.set("count", Tag::int_(1));
            auto trim = Tag::compound();
            trim.set("material", Tag::string("minecraft:gold"));
            trim.set("pattern", Tag::string("minecraft:coast"));
            auto c = Tag::compound();
            c.set("minecraft:trim", std::move(trim));
            armor.set("components", std::move(c));
            items.push(std::move(armor));
            auto banner = Tag::compound();
            banner.set("Slot", Tag::byte(12));
            banner.set("id", Tag::string("minecraft:white_banner"));
            banner.set("count", Tag::int_(1));
            auto layers = Tag::list(TagType::compound);
            auto layer = Tag::compound();
            layer.set("pattern", Tag::string("minecraft:stripe_top"));
            layer.set("color", Tag::string("red"));
            layers.push(std::move(layer));
            auto bc = Tag::compound();
            bc.set("minecraft:banner_patterns", std::move(layers));
            bc.set("minecraft:base_color", Tag::string("lime"));
            banner.set("components", std::move(bc));
            items.push(std::move(banner));
        }
        chest.set("Items", std::move(items));
        bes.push(std::move(chest));
        auto hopper = Tag::compound();
        hopper.set("id", Tag::string("minecraft:hopper"));
        hopper.set("x", Tag::int_(2));
        hopper.set("y", Tag::int_(0));
        hopper.set("z", Tag::int_(0));
        hopper.set("TransferCooldown", Tag::int_(3));
        hopper.set("CustomName", Tag::string("named"));
        hopper.set("components", Tag::compound()); // the game writes an empty map; it is not unsupported
        bes.push(std::move(hopper));
        auto sign = Tag::compound();
        sign.set("id", Tag::string("minecraft:sign"));
        sign.set("x", Tag::int_(3));
        sign.set("y", Tag::int_(0));
        sign.set("z", Tag::int_(0));
        auto front = Tag::compound();
        front.set("has_glowing_text", Tag::byte(0));
        sign.set("front_text", std::move(front));
        sign.set("is_waxed", Tag::byte(1));
        bes.push(std::move(sign));
        c.set("block_entities", std::move(bes));
        const auto dir = root / "entities-world";
        hand_made_world(dir, {{{0, 0}, std::move(c)}});
        // Item entities and a mob in the entity region.
        auto ents = Tag::compound();
        ents.set("DataVersion", Tag::int_(anvil::supported_data_version));
        ents.set("Position", Tag::int_array({0, 0}));
        auto list = Tag::list(TagType::compound);
        const auto doubles = [](double a, double b, double c) {
            auto l = Tag::list(TagType::double_);
            l.push(Tag::double_(a));
            l.push(Tag::double_(b));
            l.push(Tag::double_(c));
            return l;
        };
        auto drop = Tag::compound();
        drop.set("id", Tag::string("minecraft:item"));
        drop.set("Pos", doubles(4.5, 1.25, 4.5));
        drop.set("Motion", doubles(0.0, -0.04, 0.0));
        drop.set("Age", Tag::short_(20));
        auto stack = Tag::compound();
        stack.set("id", Tag::string("minecraft:wheat"));
        stack.set("count", Tag::int_(3));
        drop.set("Item", std::move(stack));
        list.push(std::move(drop));
        auto pig = Tag::compound();
        pig.set("id", Tag::string("minecraft:pig"));
        pig.set("Pos", doubles(6.5, 1.0, 6.5));
        list.push(std::move(pig));
        ents.set("Entities", std::move(list));
        write(dir / "entities" / "r.0.0.mca", region({{{0, 0}, std::move(ents)}}, 1));
        const auto rejected = anvil::import_world(dir, bundle());
        require(!rejected, "rejected");
        for (const auto* kind : {"item examplemod:gizmo", "item component minecraft:damage with an invalid value (2)",
                                 "item component minecraft:enchantments", "entity minecraft:pig"})
            require(rejected.error().find(kind) != std::string::npos, std::format("names {}: {}", kind, rejected.error()));
        require(rejected.error().find("hopper") == std::string::npos && rejected.error().find("sign") == std::string::npos,
                "names and block entities of other blocks are kept: " + rejected.error());
        const auto r = anvil::import_world(dir, bundle(), {.unsupported = anvil::Unsupported::substitute});
        require(r.has_value(), "substituted");
        const auto* c0 = block_entity_at(r->state, {1, 0, 0});
        require(c0 && c0->slots[0] == ItemStack{items::redstone, 64} && c0->slots[5].empty(), "supported items kept");
        require(c0->slots[6].item == items::stone && c0->slots[6].count == 2 && c0->slots[6].components.added().size() == 2,
                "a custom name and lore are kept");
        require(c0->slots[7] == ItemStack{items::iron_pickaxe, 1, 12}, "ordinary tool wear");
        const auto& worn = c0->slots[8];
        const auto& stone = c0->slots[9];
        require(worn.item == items::iron_pickaxe && worn.count == 1 && worn.damage == 250 &&
                items::raw_damage(worn) == 251, "the effective tool wear is capped independently of the saved value");
        require(stone.item == items::stone && stone.count == 1 && stone.damage == 0 &&
                items::raw_damage(stone) == 1, "stone retains a damage component without effective wear");
        for (const auto slot : {10, 13, 14})
            require(!c0->slots[slot].empty() && c0->slots[slot].components.empty() && items::raw_damage(c0->slots[slot]).value_or(0) == 0,
                    std::format("slot {} ({} items) is kept without the unsupported enchantment and the negative or mistyped damage{}",
                                slot, c0->slots[slot].count, losses_of(r->report)));
        require(c0->slots[11].components.added().size() == 1 && c0->slots[12].components.added().size() == 2,
                "trims, banner patterns and base colors are kept");
        // Damage, components, names and the sign's data export and come back.
        {
            auto state = r->state;
            const auto out = root / "damaged-export";
            require(anvil::export_world(state, bundle(), out, {.level_name = "damaged", .seed = 1}).has_value(), "exported");
            const auto again = anvil::import_world(out, bundle());
            require(again.has_value(), again ? "" : again.error());
            const auto* chest_again = block_entity_at(again->state, {1, 0, 0});
            require(chest_again->slots[7] == ItemStack{items::iron_pickaxe, 1, 12}, "damage round-trips");
            require(chest_again->slots[8] == worn && chest_again->slots[9] == stone,
                    "both raw damage components survive export and import");
            require(chest_again->slots[6] == c0->slots[6], "components round-trip");
            require(chest_again->slots[11] == c0->slots[11] && chest_again->slots[12] == c0->slots[12], "named entries round-trip");
            require(block_entity_at(again->state, {2, 0, 0})->components == block_entity_at(r->state, {2, 0, 0})->components,
                    "the hopper's name round-trips");
            require(block_entity_at(again->state, {3, 0, 0})->saved == block_entity_at(r->state, {3, 0, 0})->saved,
                    "the sign's data round-trips");
        }
        const auto* h = block_entity_at(r->state, {2, 0, 0});
        require(h && h->cooldown == 3 && h->components.added().size() == 1, "hopper cooldown and name");
        const auto* sign_be = block_entity_at(r->state, {3, 0, 0});
        require(sign_be && sign_be->kind == BlockType::other && !sign_be->saved.empty(), "the sign keeps its saved data");
        require(r->state.overworld().entities.size() == 1 && r->state.overworld().entities[0].item().stack == ItemStack{items::wheat, 3} &&
                    r->state.overworld().entities[0].position == Vec3{4.5, 1.25, 4.5} &&
                    r->state.overworld().entities[0].item().age == 20,
                "item entity");
        require(r->state.overworld().block_entities.size() == 3, "the sign's block entity is kept");
    });

    suite.run("malformed worlds fail cleanly", [&] {
        const auto good = chunk({0, 0}, {block("minecraft:air"), block("minecraft:stone")});
        const auto expect_error = [&](const fs::path& dir, std::string_view what, std::string_view label) {
            const auto r = anvil::import_world(dir, bundle());
            require(!r && r.error().find(what) != std::string::npos, std::format("{}: {}", label, r ? "imported" : r.error()));
        };
        expect_error(hand_made_world(root / "old", {{{0, 0}, good}}, level_dat(4188)), "DataVersion 4188", "older world");
        expect_error(root / "missing", "not a world directory", "missing directory");
        // Day time and game rules: kept when valid, rules the version lacks ignored.
        const auto with_rules = [](std::vector<std::pair<std::string, std::string>> rules, std::int64_t day) {
            auto level = level_dat();
            auto data = *level.find("Data");
            data.set("DayTime", Tag::long_(day));
            auto tag = Tag::compound();
            for (auto& [name, value] : rules) tag.set(name, Tag::string(value));
            data.set("GameRules", std::move(tag));
            level.set("Data", std::move(data));
            return level;
        };
        {
            const auto dir = hand_made_world(root / "rules", {{{0, 0}, good}},
                                             with_rules({{"doDaylightCycle", "false"}, {"randomTickSpeed", "3"}, {"spawnChunkRadius", "5"},
                                                         {"someModRule", "x"}, {"minecartMaxSpeed", "8"}},
                                                        4294967318));
            const auto r = anvil::import_world(dir, bundle());
            require(r && r->state.day_time == 4294967318
                        && r->state.game_rules == std::map<std::string, std::int32_t>{{"doDaylightCycle", 0}, {"spawnChunkRadius", 5}}
                        && std::ranges::any_of(r->report.notes, [](const std::string& n) { return n.starts_with("2 game rules"); })
                        && r->state.difficulty == 2,
                    "day time and game rules imported; normal when the file names no difficulty");
        }
        {
            const auto dir = hand_made_world(root / "rule-work", {{{0, 0}, good}},
                                             with_rules({{"randomTickSpeed", "2147483647"}, {"maxCommandChainLength", "65537"}}, 0));
            const auto r = anvil::import_world(dir, bundle());
            require(r && r->state.game_rules.at("randomTickSpeed") == 250'000 &&
                    !r->state.game_rules.contains("maxCommandChainLength") &&
                    std::ranges::count_if(r->report.notes, [](const auto& n) { return n.contains("Circuit limits"); }) == 2,
                    "the import reports both work limits and omits a value capped at its default");
        }
        expect_error(hand_made_world(root / "rule-bounds", {{{0, 0}, good}}, with_rules({{"spawnChunkRadius", "33"}}, 0)),
                     "game rule spawnChunkRadius (the invalid value 33", "a rule out of bounds");
        expect_error(hand_made_world(root / "rule-bool", {{{0, 0}, good}}, with_rules({{"keepInventory", "1"}}, 0)),
                     "game rule keepInventory (the invalid value 1", "a boolean rule");
        expect_error(hand_made_world(root / "day", {{{0, 0}, good}}, with_rules({}, -1)), "negative day time", "a negative day time");
        {
            auto level = level_dat();
            auto data = *level.find("Data");
            data.set("Difficulty", Tag::byte(4));
            level.set("Data", std::move(data));
            expect_error(hand_made_world(root / "difficulty", {{{0, 0}, good}}, level), "level.dat: difficulty (4", "a difficulty above hard");
        }
        {
            auto bad = good;
            bad.set("xPos", Tag::int_(5));
            expect_error(hand_made_world(root / "moved", {{{0, 0}, bad}}), "chunk stored in the place of another (saved as chunk 5 0)", "misplaced chunk");
        }
        {
            auto bad = chunk({0, 0}, {block("minecraft:air"), block("minecraft:stone")});
            auto sections = Tag::list(TagType::compound);
            auto s = Tag::compound();
            s.set("Y", Tag::byte(0));
            auto states = Tag::compound();
            auto pal = Tag::list(TagType::compound);
            pal.push(block("minecraft:air"));
            pal.push(block("minecraft:stone"));
            states.set("palette", std::move(pal));
            states.set("data", Tag::long_array({1, 2, 3}));
            s.set("block_states", std::move(states));
            sections.push(std::move(s));
            bad.set("sections", std::move(sections));
            expect_error(hand_made_world(root / "short", {{{0, 0}, bad}}), "wrong length", "short block array");
        }
        {
            auto bad = chunk({0, 0}, {block("minecraft:air"), block("minecraft:stone")});
            auto sections = Tag::list(TagType::compound);
            auto s = Tag::compound();
            s.set("Y", Tag::byte(0));
            auto states = Tag::compound();
            auto pal = Tag::list(TagType::compound);
            pal.push(block("minecraft:air"));
            pal.push(block("minecraft:stone"));
            states.set("palette", std::move(pal));
            states.set("data", Tag::long_array(std::vector<std::int64_t>(256, 0x0F0F0F0F0F0F0F0F)));
            s.set("block_states", std::move(states));
            sections.push(std::move(s));
            bad.set("sections", std::move(sections));
            expect_error(hand_made_world(root / "index", {{{0, 0}, bad}}), "outside its palette", "palette index");
        }
        {
            const auto dir = hand_made_world(root / "lz4", {{{0, 0}, good}});
            auto bytes = read(dir / "region" / "r.0.0.mca");
            bytes[8192 + 4] = std::byte{4};
            write(dir / "region" / "r.0.0.mca", bytes);
            expect_error(dir, "LZ4", "LZ4 chunk");
            bytes[8192 + 4] = std::byte{9};
            write(dir / "region" / "r.0.0.mca", bytes);
            expect_error(dir, "compression type 9", "unknown compression");
            bytes.resize(8192 + 100);
            write(dir / "region" / "r.0.0.mca", bytes);
            expect_error(dir, "damaged chunk", "truncated region");
        }
        // Chunks the game never re-saved keep their old version: unsupported.
        {
            auto old = good;
            old.set("DataVersion", Tag::int_(4188));
            const auto r = anvil::import_world(hand_made_world(root / "old-chunk", {{{0, 0}, old}}), bundle());
            require(!r && r.error().find("chunk of DataVersion 4188") != std::string::npos, "old chunk");
        }
        // Random damage to a valid region file never crashes the reader.
        const auto dir = hand_made_world(root / "fuzz", {{{0, 0}, good}, {{1, 0}, chunk({1, 0}, {block("minecraft:stone")})}});
        const auto original = read(dir / "region" / "r.0.0.mca");
        circuit::gameplay::Rng rng(3);
        std::size_t failures = 0;
        for (int round = 0; round < 400; ++round) {
            auto bytes = original;
            for (int e = 0; e < 1 + static_cast<int>(rng.bounded(6)); ++e)
                bytes[rng.bounded(static_cast<std::uint32_t>(bytes.size()))] = static_cast<std::byte>(rng.bounded(256));
            write(dir / "region" / "r.0.0.mca", bytes);
            if (!anvil::import_world(dir, bundle())) ++failures;
        }
        std::cout << std::format("  {} of 400 damaged region files were refused\n", failures);
    });

    suite.run("exports never overwrite and leave no partial world", [&] {
        auto engine = make_engine(bundle(), 1);
        engine->advance({{1, AddTicket{1, {0, 0}, 1}}});
        engine->advance({{2, SetBlock{{1, 1, 1}, blocks::stone().raw(), std::nullopt}}});
        const auto state = engine->dump();
        const auto target = root / "exists";
        fs::create_directories(target);
        require(!anvil::export_world(state, bundle(), target), "existing target refused");
        require(fs::is_empty(target), "existing target untouched");
        auto pending = state;
        pending.level(circuit::contracts::DimensionId::overworld).block_events.push_back({{0, 0, 0}, BlockType::piston, 0, 0});
        require(!anvil::export_world(pending, bundle(), root / "pending"), "pending block events refused");
        require(!fs::exists(root / "pending") && !fs::exists(root / "pending.partial"), "no partial world");
    });

    suite.run("configured spawner import needs a compatible reader and destination", [&] {
        const auto source = hand_made_world(root / "no-spawners", {{{}, chunk({}, {block("minecraft:air")})}});
        const auto& current = **BundleRegistry::select_for_replay("java-1.21.8", portal_rules);
        const auto& previous = **BundleRegistry::select_for_replay("java-1.21.8", player_rules);
        anvil::ImportOptions in{.read_passive_spawners = true};
        require(!anvil::import_world(source, current, in), "missing namespace");
        in.entity_namespace = circuit::entity::Uuid{12, 3};
        require(!anvil::import_world(source, previous, in), "wrong rules");
        require(anvil::import_world(source, bundle()).has_value(), "ordinary import is unchanged");
    });

    suite.run("an empty overworld is optional but a second overworld cannot hide a configured spawner", [&] {
        for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
            const auto& version = **BundleRegistry::select_for_replay(game, portal_rules);
            const auto dir = root / std::format("duplicate-overworld-{}", game);
            WorldDump world;
            world.entity_namespace = circuit::entity::Uuid{12, 34};
            world.next_entity_id = 1;
            anvil::ExportOptions out{.expected_entity_namespace = world.entity_namespace};
            require(anvil::export_world(world, version, dir / "absent", out).value().chunks == 0, "no level needs no terrain");
            auto& level = world.level(DimensionId::overworld);
            require(anvil::export_world(world, version, dir / "empty", out).value().chunks == 0, "empty overworld");
            const BlockPos pos{1, 0, 0};
            level.chunks.push_back({.pos = chunk_of(pos)});
            level.blocks.emplace_back(pos, registry_block("spawner").raw());
            auto& be = level.block_entities.emplace_back(pos, BlockEntity{}).second;
            be.kind = BlockType::other;
            be.spawner = PassiveSpawner{AnimalSpecies::cow};
            level.next_block_entity_order = 1;
            require(anvil::export_world(world, version, dir / "valid", out).value().block_entities == 1, "valid cage");
            world.levels.insert(world.levels.begin(), LevelDump{});
            const auto target = dir / "duplicate";
            for (const bool all : {false, true}) {
                out.write_dimensions = all;
                require(!anvil::export_world(world, version, target, out) && !fs::exists(target) &&
                        !fs::exists(dir / "duplicate.partial"), "the first, empty level cannot win");
            }
        }
    });

    suite.run("a configured passive spawner uses one matching species and survives double Anvil conversion", [&] {
        for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
            const auto& version = **BundleRegistry::select_for_replay(game, portal_rules);
            const auto& legacy = **BundleRegistry::select_for_replay(game, player_rules);
            constexpr circuit::entity::Uuid ns{29, 91};
            const anvil::ImportOptions active{.entity_namespace = ns, .read_passive_spawners = true};
            const anvil::ExportOptions out{.expected_entity_namespace = ns};
            const auto dir = root / std::format("passive-cages-{}", game);
            const auto create = [&](Tag be, bool present = true, bool hosted = true) {
                auto column = chunk({}, {block("minecraft:air"), block(hosted ? "minecraft:spawner" : "minecraft:stone")}, 2);
                column.set("DataVersion", Tag::int_(version.data_version));
                auto list = Tag::list(TagType::compound);
                if (present) list.push(std::move(be));
                column.set("block_entities", std::move(list));
                return hand_made_world(dir / "src", {{{}, std::move(column)}}, level_dat(version.data_version));
            };
            const auto profile = [&](const char* id) {
                auto entry = Tag::compound();
                auto animal = Tag::compound();
                animal.set("id", Tag::string(id));
                entry.set("entity", std::move(animal));
                auto choice = Tag::compound();
                choice.set("weight", Tag::int_(1));
                choice.set("data", entry);
                auto choices = Tag::list(TagType::compound);
                choices.push(std::move(choice));
                auto be = Tag::compound();
                be.set("Delay", Tag::short_(31));
                be.set("SpawnPotentials", std::move(choices));
                be.set("SpawnData", std::move(entry));
                be.set("MaxNearbyEntities", Tag::short_(5));
                be.set("MinSpawnDelay", Tag::short_(17));
                be.set("MaxSpawnDelay", Tag::short_(200));
                be.set("SpawnCount", Tag::short_(3));
                be.set("SpawnRange", Tag::short_(2));
                be.set("RequiredPlayerRange", Tag::short_(15));
                be.set("id", Tag::string("minecraft:mob_spawner"));
                be.set("x", Tag::int_(1));
                be.set("y", Tag::int_(0));
                be.set("z", Tag::int_(0));
                be.set("keepPacked", Tag::byte(0));
                if (version.protocol == 772) be.set("components", Tag::compound());
                return be;
            };
            for (auto species : {AnimalSpecies::cow, AnimalSpecies::pig, AnimalSpecies::sheep, AnimalSpecies::chicken}) {
                const std::string id(entity_kind_name(*animal_kind(species)));
                const auto source = create(profile(id.c_str()));
                const auto inert = anvil::import_world(source, version, {.entity_namespace = ns}).value();
                const auto& raw = inert.state.overworld().block_entities.front().second;
                require(!raw.spawner && !raw.saved.bytes().empty(), "default import keeps raw data");
                auto live = anvil::import_world(source, version, active).value();
                const auto& instance = live.state.overworld().block_entities.front().second;
                require(instance.saved.bytes().empty() &&
                        instance.spawner == PassiveSpawner{species, 31, 17, 200, 3, 5, 15, 2}, "active clock and bounds");
                const auto copy = dir / std::format("output-{}", static_cast<int>(species));
                anvil::export_world(live.state, version, copy, out).value();
                const auto revived = anvil::import_world(copy, version, active).value();
                require(revived.state.overworld().block_entities == live.state.overworld().block_entities,
                        "active values survive export and import");
                const auto opaque = anvil::import_world(copy, version, {.entity_namespace = ns}).value();
                require(opaque.state.overworld().block_entities.front().second == raw, "exact canonical block entity");
                require(!anvil::export_world(live.state, version, copy, out), "no overwrite");
                const auto bad = dir / "invalid";
                const auto refuse = [&](const VersionBundle& bundle) {
                    require(!anvil::export_world(live.state, bundle, bad, out) &&
                            !fs::exists(bad) && !fs::exists(dir / "invalid.partial"), "no partial output");
                };
                refuse(legacy);
                auto& level = live.state.level(DimensionId::overworld);
                level.block_entities.front().second.spawner->count = 0;
                refuse(version);
                level.block_entities.front().second.spawner->count = 3;
                level.chunks.clear();
                refuse(version);
            }
            const anvil::ImportOptions expanded{.entity_namespace = ns, .read_mob_spawners = true};
            auto together = expanded;
            together.read_passive_spawners = true;
            for (auto kind : circuit::gameplay::spawner_kinds) {
                const std::string id(entity_kind_name(kind));
                const auto source = create(profile(id.c_str()));
                if (kind == EntityKind::happy_ghast && version.protocol == 769) {
                    require(!anvil::import_world(source, version, expanded), "1.21.4 has no happy ghast to spawn");
                    continue;
                }
                const auto inert = anvil::import_world(source, version, {.entity_namespace = ns}).value();
                const auto& raw = inert.state.overworld().block_entities.front().second;
                require(!raw.spawner && !raw.saved.bytes().empty(), "all profiles default to opaque");
                if (!animal_species(kind))
                    require(!anvil::import_world(source, version, active), "passive-only activation stays narrow");
                require(!anvil::import_world(source, version, {.read_mob_spawners = true}) &&
                        !anvil::import_world(source, legacy, expanded), "expanded mode needs world identity and v15");
                const auto live = anvil::import_world(source, version, expanded).value();
                PassiveSpawner expected{AnimalSpecies::cow, 31, 17, 200, 3, 5, 15, 2};
                require(circuit::gameplay::set_spawner_target(expected, kind) &&
                        live.state.overworld().block_entities.front().second.spawner == expected,
                        "the chosen mob and all seven clock and range fields survive activation");
                const auto copy = dir / std::format("mob-{}", static_cast<int>(kind));
                anvil::export_world(live.state, version, copy, out).value();
                const auto back = anvil::import_world(copy, version, together).value();
                require(back.state.overworld().block_entities == live.state.overworld().block_entities,
                        "combined flags preserve the wider configuration");
                const auto opaque = anvil::import_world(copy, version, {.entity_namespace = ns}).value();
                require(opaque.state.overworld().block_entities.front().second == raw, "canonical mob block entity");
            }
            // The default refuses such a cage. Substitution names it and leaves
            // an empty spawner, never a cage with other contents.
            const auto reject = [&](Tag be, bool present = true, bool hosted = true) {
                const auto source = create(std::move(be), present, hosted);
                for (const auto& mode : {active, expanded, together}) {
                    auto substitute = mode;
                    substitute.unsupported = anvil::Unsupported::substitute;
                    const auto read = anvil::import_world(source, version, substitute);
                    require(read.has_value(), read ? "" : read.error());
                    require(std::ranges::none_of(read->state.overworld().block_entities,
                                                 [](const auto& entry) { return entry.second.spawner.has_value(); }),
                            "no lossy activation");
                    require(present ? !anvil::import_world(source, version, mode) && !read->report.losses.empty()
                                    : read->report.losses.empty(), "a record that is lost is named");
                }
            };
            const auto cow = profile("minecraft:cow");
            auto wrong = [&](const char* key, Tag tag) {
                auto copy = cow;
                copy.set(key, std::move(tag));
                reject(std::move(copy));
            };
            auto hostile = profile("minecraft:zombie");
            hostile.set("SpawnPotentials", *profile("minecraft:drowned").find("SpawnPotentials"));
            // Both official servers save such a list and draw from it (spawnerA).
            const auto planned = [&](Tag be, std::size_t count, bool drawn) {
                const auto source = create(std::move(be));
                require(!anvil::import_world(source, version, active), "passive-only activation stays narrow");
                const auto live = anvil::import_world(source, version, expanded).value();
                const auto& cell = live.state.overworld().block_entities.front().second;
                require(cell.spawner && cell.plan && cell.plan->potentials.size() == count && cell.plan->drawn() == drawn, "candidates");
                const auto copy = dir / std::format("plan-{}-{}", count, drawn);
                fs::remove_all(copy);
                anvil::export_world(live.state, version, copy, out).value();
                require(anvil::import_world(copy, version, expanded).value().state.overworld().block_entities ==
                        live.state.overworld().block_entities, "candidates survive export and import");
            };
            planned(std::move(hostile), 1, true);
            auto pair = profile("minecraft:cow");
            {
                auto choices = *profile("minecraft:sheep").find("SpawnPotentials");
                auto choice = profile("minecraft:zombie").find("SpawnPotentials")->items()[0];
                choice.set("weight", Tag::int_(7));
                auto data = *choice.find("data");
                auto subject = *data.find("entity");
                subject.set("IsBaby", Tag::byte(1));
                subject.set("PersistenceRequired", Tag::byte(1));
                data.set("entity", std::move(subject));
                data.set("custom_spawn_rules", Tag::compound());
                choice.set("data", std::move(data));
                choices.push(std::move(choice));
                pair.set("SpawnPotentials", std::move(choices));
            }
            planned(pair, 2, true);
            auto undrawn = Tag::compound();
            for (const auto& name : pair.keys()) if (name != "SpawnData") undrawn.set(name, *pair.find(name));
            planned(std::move(undrawn), 2, false);
            // An egg used on a cage leaves SpawnData with an empty list
            // (clicks.txt). That state is kept, not refused.
            auto chosen = cow;
            chosen.set("SpawnPotentials", Tag::list(TagType::compound));
            planned(std::move(chosen), 0, true);
            hostile = profile("minecraft:creeper");
            hostile.set("Delay", Tag::short_(-2));
            reject(std::move(hostile));
            hostile = profile("minecraft:cod");
            hostile.set("CustomName", Tag::string("Cage"));
            reject(std::move(hostile));
            reject(cow, false);
            reject(cow, true, false);
            reject(profile("minecraft:warden"));
            wrong("SpawnPotentials", *profile("minecraft:warden").find("SpawnPotentials"));
            wrong("Delay", Tag::int_(31));
            wrong("Delay", Tag::short_(-2));
            wrong("SpawnRange", Tag::short_(9));
            wrong("keepPacked", Tag::byte(1));
            wrong("x", Tag::short_(1));
            wrong("CustomName", Tag::string("Cage"));
        }
    });

    suite.run("Anvil preserves pending hopper cooldowns only with player rules", [&] {
        for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
            const auto& legacy = **BundleRegistry::select_for_simulation(version);
            const auto& identity = **BundleRegistry::select_for_replay(version, identity_rules);
            const auto& players = **BundleRegistry::select_for_replay(version, player_rules);
            const circuit::entity::Uuid ns{67, 433};
            const anvil::ImportOptions in{.entity_namespace = ns};
            const anvil::ExportOptions out{.expected_entity_namespace = ns};
            const auto dir = root / std::format("hopper-transfer-{}", version);
            const auto make = [&](std::optional<Tag> timer, bool present = true) {
                auto column = chunk({}, {block("minecraft:air"), block("minecraft:hopper", {{"enabled", "true"}, {"facing", "down"}})}, 2);
                column.set("DataVersion", Tag::int_(players.data_version));
                auto list = Tag::list(TagType::compound);
                if (present) {
                    auto be = Tag::compound();
                    be.set("id", Tag::string("minecraft:hopper"));
                    be.set("x", Tag::int_(1));
                    be.set("y", Tag::int_(0));
                    be.set("z", Tag::int_(0));
                    if (timer) be.set("TransferCooldown", std::move(*timer));
                    list.push(std::move(be));
                }
                column.set("block_entities", std::move(list));
                return hand_made_world(dir / "src", {{{}, std::move(column)}}, level_dat(players.data_version));
            };
            const auto check = [](const auto& result, int expected) {
                const auto* h = block_entity_at(result.state, {1, 0, 0});
                require(h && h->kind == BlockType::hopper && h->slots.size() == 5 && h->ticked == 0 && h->cooldown == expected,
                        "explicit cooldown survives, last tick is local to the simulator");
            };
            for (int value : {-1, 0, 1, 7, 8, 9, 127, 128, 254, 255}) {
                const auto source = make(Tag::int_(value));
                const auto old = std::clamp(value, 0, 8);
                check(anvil::import_world(source, legacy).value(), old);
                check(anvil::import_world(source, identity, in).value(), old);
                const auto imported = anvil::import_world(source, players, in).value();
                check(imported, value);
                const auto target = dir / std::format("keep-{}", value);
                anvil::export_world(imported.state, players, target, out).value();
                check(anvil::import_world(target, players, in).value(), value);
            }
            for (const auto& value : {Tag::byte(-1), Tag::short_(-1), Tag::long_(-1)})
                check(anvil::import_world(make(value), players, in).value(), -1);
            for (bool present : {false, true}) {
                const auto result = anvil::import_world(make({}, present), players, in).value();
                check(result, 0);
                require(result.report.unsupported.empty() && result.report.block_entities == std::size_t(present),
                        "missing data has no explicit initial value");
                if (!present) require(std::ranges::any_of(result.report.notes, [](const auto& note) {
                    return note.contains("block entities were missing");
                }), "missing block entity is reported");
            }
            for (const auto& [value, old] : std::vector<std::pair<Tag, int>>{
                     {Tag::int_(-2), 0}, {Tag::int_(256), 8}, {Tag::long_(INT64_MAX), 8}, {Tag::long_(INT64_MIN), 0},
                     {Tag::string("-1"), 0}, {Tag::float_(-1), 0}, {Tag::compound(), 0}}) {
                const auto source = make(value);
                check(anvil::import_world(source, legacy).value(), old);
                check(anvil::import_world(source, identity, in).value(), old);
                const auto result = anvil::import_world(source, players, in);
                require(!result && result.error().contains("TransferCooldown"), "reject invalid timer");
                auto relaxed = in;
                relaxed.unsupported = anvil::Unsupported::substitute;
                const auto substituted = anvil::import_world(source, players, relaxed).value();
                check(substituted, old);
                require(substituted.report.unsupported.size() == 1 &&
                        substituted.report.unsupported.begin()->first.contains("TransferCooldown") &&
                        substituted.report.unsupported.begin()->second == 1, "explicit substitution reports the invalid field");
            }
            const auto reject = [&](const auto& state, const auto& selected, const auto& options) {
                const auto target = dir / "refused";
                const auto result = anvil::export_world(state, selected, target, options);
                require(!result && result.error().contains("cooldown") && !fs::exists(target) && !fs::exists(target.string() + ".partial"),
                        "invalid cooldown is refused before publication");
            };
            const auto saved = anvil::import_world(make(Tag::int_(-1)), players, in).value();
            reject(saved.state, identity, out);
            auto old = saved.state;
            old.entity_namespace.reset();
            reject(old, legacy, anvil::ExportOptions{});
            for (int bad : {-2, 256, -32768, 32767}) {
                auto copy = saved.state;
                copy.level(DimensionId::overworld).block_entities.front().second.cooldown = static_cast<std::int16_t>(bad);
                reject(copy, players, out);
            }
            for (int which : {0, 1, 2}) {
                auto copy = saved.state;
                auto& be = copy.level(DimensionId::overworld).block_entities.front().second;
                if (which == 0) be.ticked = 1;
                if (which == 1) be.kind = BlockType::chest;
                if (which == 2) be.slots.pop_back();
                reject(copy, players, out);
            }
        }
    });

    // The cases run in finish(); the directory goes after them.
    const int code = suite.finish();
    std::error_code ec;
    fs::remove_all(root, ec);
    return code;
}
