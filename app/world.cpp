// SPDX-License-Identifier: AGPL-3.0-only
#include "../src/server/block_interpreter.hpp"
#include "../src/server/entity_data.hpp"
#include "../src/server/pack_reload.hpp"
#include "../src/server/editor_data.hpp"
#include "../src/server/world_generator.hpp"
#include "world.hpp"
#include "fault_repair.hpp"
#include "../src/server/anvil_experiment.hpp"
#include "../src/server/anvil_density.hpp"
#include "../src/server/biome_zoom.hpp"
#include "../src/server/flat_tree.hpp"
#include "../src/server/density_preset.hpp"
#include <circuit/gameplay/work_limits.hpp>
#include <circuit/gameplay/structure_window.hpp>
#include "../src/server/structure_program.hpp"
#include "../src/server/wire.hpp"
#include "../src/server/storage_edit.hpp"
#include <circuit/runtime/strict.hpp>
#include <circuit/runtime/interrupt.hpp>
#include <circuit/gameplay/avatars.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/light.hpp>
#include <circuit/gameplay/physics.hpp>
#include <algorithm>
#include <bit>
#include <cstdlib>
#include <cmath>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <new>
#include <random>
#include <ranges>
#include <set>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace circuit::app {
using namespace contracts;
namespace {
constexpr auto metadata = "circuit:server";
constexpr auto overworld = DimensionId::overworld;
constexpr std::uint32_t spawn_ticket = 1;

bool retained_on_startup(const gameplay::Ticket& ticket, bool typed) {
    return typed && ticket.id != spawn_ticket && (ticket.type == TicketType::forced || ticket.type == TicketType::portal);
}

bool permanent_forced_chunk(const gameplay::Ticket& t, bool typed) {
    return retained_on_startup(t, typed) && t.type == TicketType::forced && !t.radius && t.level == 31 && !t.expires;
}

bool managed_forced_chunk(const gameplay::Ticket& t, bool typed) {
    return t.dimension == overworld && permanent_forced_chunk(t, typed);
}

std::optional<AddTicket> start_ticket(const VersionBundle& bundle, BlockPos spawn, std::int32_t radius) {
    if (!radius) return {};
    const AddTicket ticket{spawn_ticket, chunk_of(spawn), 0, TicketType::start, static_cast<std::uint8_t>(32 - radius)};
    // Validate the entire ring before removing an existing start ticket.
    if (!gameplay::TicketSet{}.add(ticket, overworld, 0, bundle.limits))
        throw std::invalid_argument("spawnChunkRadius would load columns outside the world border");
    return ticket;
}

void require(storage::Status status) {
    if (!status) throw std::runtime_error(status.error());
}

namespace fs = std::filesystem;

constexpr std::array<std::string_view, 5> access_lists{"ops.json", "whitelist.json", "banned-players.json", "banned-ips.json", "usercache.json"};

// Whether a world's very first save was interrupted: a crash or power loss
// left some of its files but no manifest. There is no history to lose. A log
// that holds input or any later generation belongs to a world that did have
// a manifest, and must never be replaced by a new one.
bool interrupted_creation(const fs::path& root) {
    if (fs::exists(fs::symlink_status(root / "manifest"))) return false;
    constexpr std::string_view first = "00000000000000000000-0000000001";
    for (const auto& entry : fs::directory_iterator(root)) {
        const auto name = entry.path().filename().string();
        std::string_view base = name;
        if (name == storage::lock_file_name) {
            // Circuit writes its process ID. Other games use this name too.
            std::ifstream file(entry.path(), std::ios::binary);
            const std::string holder{std::istreambuf_iterator<char>(file), {}};
            if (!std::ranges::all_of(holder, [](char c) { return (c >= '0' && c <= '9') || c == '\n' || !c; })) return false;
            continue;
        }
        if (name == "manifest.tmp" || (name == "datapacks" && !entry.is_symlink() && entry.is_directory())) continue;
        // The owner may put the lists of an official server here first.
        if (std::ranges::contains(access_lists, name)) continue;
        if (name == std::format("wal-{}.log", first)) {
            if (entry.file_size() > 16) return false;
            continue;
        }
        if (base.ends_with(".tmp")) base.remove_suffix(4);
        const bool column = base.starts_with("col-") && base.ends_with(".bin") && base.size() == 72;
        if (!column && base != std::format("gen-{}.bin", first)) return false;
    }
    return true;
}

// WorldDirectory::acquire writes the lock file. Refuse unrelated directories
// before even attempting to take ownership, including Anvil's session.lock.
void check_directory(const fs::path& root, bool creating) {
    if (!fs::exists(fs::symlink_status(root))) return;
    if (!fs::is_directory(root)) throw std::invalid_argument("world path is not a directory");
    if (fs::is_empty(root)) return;
    if (creating) throw std::invalid_argument("import requires an empty or missing destination");
    for (const auto& entry : fs::directory_iterator(root)) {
        const auto name = entry.path().filename();
        // Structure files, see World::keep_templates, and packs, see World::adopt_packs.
        if ((name == "generated" || name == "datapacks") && !entry.is_symlink() && entry.is_directory()) continue;
        if (name == "level.dat" || name == "level.dat_old" || name == "region" || entry.is_symlink() ||
            !entry.is_regular_file() || entry.hard_link_count() != 1)
            throw std::invalid_argument("unsafe world entry: " + entry.path().string());
    }
    if (interrupted_creation(root)) return;
    std::ifstream manifest(root / "manifest", std::ios::binary);
    char header[16]{};
    const std::string_view version(header, sizeof header);
    if (!manifest.read(header, sizeof header) || (version != "circuit-world 1\n" && version != "circuit-world 2\n"))
        throw std::invalid_argument("world directory must be empty or contain a Circuit manifest");
}

void disjoint(const fs::path& a, const fs::path& b) {
    const auto first = fs::weakly_canonical(fs::absolute(a));
    const auto second = fs::weakly_canonical(fs::absolute(b));
    const auto [left, right] = std::mismatch(first.begin(), first.end(), second.begin(), second.end());
    if (left == first.end() || right == second.end())
        throw std::invalid_argument("source and destination must be separate directories");
}

std::int32_t flat_surface(const VersionBundle& bundle, const gameplay::FlatLayers& layers) {
    auto states = gameplay::expand_flat_layers(bundle, layers);
    if (!states) throw std::invalid_argument(states.error());
    return bundle.world.min_y + static_cast<std::int32_t>(states->size()) - 1;
}

// Version 12 scatters the roots inside each column. Versions 11 and
// 10 use the column origin, with variable and fixed heights respectively.
// Version 9 adds a platform to the void preset.
// Version 8 is exclusive to the empty generator. The floor field is a
// sentinel below the world. Store a zero layer count, the biome, the
// experiment name (empty for vanilla), and presence of structure_overrides.
// Version 7 records an experiment with the pack fingerprint. The
// manifest already binds the release. Store the biome even for plains
// and use a zero layer count for an ordinary single-floor generator.
// Version 6 appends a non-plains biome to the explicit layer list.
// Version 5 adds the layer list for explicitly layered worlds. Keep the
// version 4 representation for single-floor worlds and historical upgrades.
// Version 4 selects the live chunk lifecycle and records whether startup
// still needs to clear the untyped tickets of a version 1 or 2 world.
// Version 3 introduced typed tickets, version 2 data packs.
bool staged_structures(const gameplay::Terrain::Handle& terrain) {
    if (terrain) for (const auto level : contracts::level_order)
        if (const auto* field = terrain->select(level); field && field->structures()) return true;
    return false;
}

void bind_stages(runtime::EngineOptions& options) {
    if (options.terrain) for (const auto level : contracts::level_order) {
        const auto* field = options.terrain->select(level);
        if (field && field->structures())
            options.structure_programs[static_cast<std::size_t>(level)] = field->structures();
    }
}

std::optional<gameplay::StructureSettings> read_structure_prefix(protocol::Reader& r, bool* staged = nullptr) {
    const auto generate = r.boolean();
    const auto mode = r.u8();
    const auto count = r.length(gameplay::StructureSettings::max_sets, 2);
    if (!generate || !mode || *mode > 3 || !count) return {};
    if (*mode == 3) {
        if (!staged || !*generate || *count) return {};
        *staged = true;
    }
    gameplay::StructureSettings settings{*generate, *mode == 1};
    settings.scalar = *mode == 2;
    for (std::size_t i = 0; i < *count; ++i) {
        auto name = r.string(contracts::max_storage_id_bytes);
        if (!name) return {};
        settings.flat_sets.push_back(std::move(*name));
    }
    if (!settings.customized() || !settings.valid()) return {};
    return settings;
}

// Prefix 300 precedes all others: the generator revision of a world whose
// columns come from a generator. A world without it keeps the original one.
constexpr std::int32_t revision_prefix = 300;

template <class Prefix>
bool read_revision(protocol::Reader& r, Prefix& prefix, server::GeneratorRevision& revision,
                   server::GeneratorRevision newest) {
    if (prefix != revision_prefix) return true;
    const auto saved = r.varint();
    if (!saved || *saved <= static_cast<std::int32_t>(server::GeneratorRevision::original) ||
        *saved > static_cast<std::int32_t>(newest))
        return false;
    revision = static_cast<server::GeneratorRevision>(*saved);
    prefix = r.varint();
    return true;
}

bool fits_generator(const gameplay::StructureSettings& settings, bool noise,
                    const std::optional<gameplay::VoidPreset>& empty) {
    if (noise) return !settings.inherit_flat && settings.flat_sets.empty();
    if (empty) return !settings.inherit_flat && (settings.flat_sets.empty() || empty->explicit_structure_overrides);
    return true;
}

std::vector<std::byte> encode(std::int32_t floor, BlockPos spawn, std::uint64_t admission, std::uint64_t ticket,
                              const std::string& fingerprint, bool typed, const gameplay::FlatLayers& layers,
                              std::string_view biome, std::string_view experiment,
                              std::optional<gameplay::VoidPreset> empty,
                              const std::optional<gameplay::FlatTree>& trees = {}, float angle = 0.f,
                              std::string_view preset = {}, const gameplay::Terrain::Handle& terrain = {},
                              bool habitat = false, bool independent = false, bool bonus_chest = false,
                              const gameplay::StructureSettings& structures = {},
                              server::GeneratorRevision revision = server::GeneratorRevision::original) {
    if (admission > INT64_MAX || ticket > INT32_MAX) throw std::overflow_error("world counters exhausted");
    protocol::Writer w;
    if (trees && (!typed || layers.empty() || empty || fingerprint == "none" || !experiment.empty()))
        throw std::logic_error("inconsistent flat tree world settings");
    const auto version = trees ? (trees->in_square ? 12 : trees->varies() ? 11 : 10) : empty ? (empty->start_platform ? 9 : 8) :
                         !experiment.empty() ? 7 : biome != "minecraft:plains" ? 6 : layers.empty() ? 4 : 5;
    if (empty) {
        if (!typed || !layers.empty() || biome != "minecraft:the_void")
            throw std::logic_error("inconsistent empty world settings");
    } else if (biome != "minecraft:plains" && layers.empty())
        throw std::logic_error("missing flat layers for saved biome");
    if (revision != server::GeneratorRevision::original) {
        if (!typed || (!terrain && (!structures.generate || structures.flat_sets.empty())))
            throw std::logic_error("a generator revision without a generator");
        w.varint(revision_prefix).varint(static_cast<std::int32_t>(revision));
    }
    // Prefix 26 retains a disabled source's set list as well. References
    // in existing columns have their own independent checkpoint format.
    const bool staged = staged_structures(terrain);
    if (staged && (!structures.generate || preset.empty() || bonus_chest))
        throw std::logic_error("inconsistent spatial structure stage");
    if (structures.customized()) {
        if (!typed || !structures.valid() || !fits_generator(structures, !preset.empty(), empty))
            throw std::logic_error("inconsistent structure selection");
        w.varint(26).boolean(structures.generate).u8(staged ? 3 : structures.scalar ? 2 : structures.inherit_flat ? 1 : 0)
            .varint(static_cast<std::int32_t>(structures.flat_sets.size()));
        for (const auto& id : structures.flat_sets) w.string(id, contracts::max_storage_id_bytes);
    }
    // Prefix 25 binds the natural creature pass to the named source.
    // The old fixed-plains mode retains its more restrictive encoding.
    const bool populated = habitat && terrain;
    if (populated) {
        if (!typed || !terrain->has_population() || preset.empty())
            throw std::logic_error("missing spatial population tables");
        w.varint(25);
    }
    // Prefix 24 records a completed creation option. The actual sealed
    // or opened inventory, if still present, lives with its column.
    if (bonus_chest) {
        if (!typed) throw std::logic_error("invalid bonus chest history");
        w.varint(24);
    }
    // Version 23 wraps a bound generator. Spawn coordinates stay in the
    // inner record, independent of the origin used to validate its surface.
    if (independent) {
        if ((habitat && !populated) || (!trees && preset.empty()) || !std::isfinite(angle))
            throw std::logic_error("invalid independent spawn");
        w.varint(23).f32(angle);
    }
    // Keep the spawning phase replayable even when no animal survives.
    if (habitat && !populated) {
        if (!typed || (version != 4 && version != 5) || !preset.empty() || terrain ||
            spawn != BlockPos{0, floor, 0} || std::bit_cast<std::uint32_t>(angle))
            throw std::logic_error("invalid passive spawning generator");
        w.varint(17);
    }
    // Version 14 stores a vertical profile with its layers. Version 15
    // identifies a spatial graph and has no single shared layer list.
    // Version 16 requires an explicit biome source in addition to the graph.
    // Version 22 requires the column-local climate tie rule, including on
    // recovery of omitted columns. Older worlds keep their original rule.
    const bool spatial = static_cast<bool>(terrain);
    if (spatial || !preset.empty()) {
        const bool selected = spatial && version == 7 && server::builtin_world_preset(preset) &&
            server::world_experiment(experiment) && layers.empty() && biome == "minecraft:plains";
        if (!server::world_preset_name(preset) || (!selected && version != (spatial ? 4 : 5)) ||
            !typed || fingerprint == "none" ||
            (!independent && (spawn != BlockPos{0, floor, 0} || std::bit_cast<std::uint32_t>(angle))))
            throw std::logic_error("inconsistent density preset");
        const auto field = terrain ? terrain->biomes() : nullptr;
        const bool local = field && field->climate_ties() == gameplay::ClimateTies::column;
        if (server::builtin_world_preset(preset) && !local)
            throw std::logic_error("built-in noise presets require the original spatial climate");
        w.varint(!terrain ? 14 : !field ? 15 : local ? 22 : 16).string(preset, 256);
    }
    // A flat blob needs the original seed even when the height and
    // placement are fixed. Earlier readers must reject this profile.
    // The original pack fingerprint binds the ordered pool. Keep a
    // prefix even if every source always draws exactly one attempt.
    if (trees && !trees->choices.empty()) w.varint(21).varint(trees->attempts);
    else if (trees && trees->attempts != 1) w.varint(20).varint(trees->attempts);
    if (trees && trees->rarity) w.varint(19).varint(trees->rarity);
    if (trees && trees->blob) w.varint(18);
    // Version 13 prefixes a present heading to one ordinary live-world
    // record. Positive zero keeps the historical byte representation.
    if (!std::isfinite(angle) || (empty && angle != 0.f)) throw std::logic_error("invalid spawn angle");
    if (!independent && std::bit_cast<std::uint32_t>(angle)) w.varint(13).f32(angle);
    w.varint(version).i32(floor).i32(spawn.x).i32(spawn.y).i32(spawn.z)
        .i64(static_cast<std::int64_t>(admission)).i32(static_cast<std::int32_t>(ticket)).string(fingerprint, 64).boolean(typed);
    if (version >= 5) {
        w.varint(static_cast<std::int32_t>(layers.size()));
        for (const auto& layer : layers) w.string(layer.block, 64).varint(layer.height);
    }
    if (version >= 6) w.string(biome, 64);
    if (version >= 7) w.string(experiment, 64);
    if (empty) w.boolean(empty->explicit_structure_overrides);
    return w.take();
}

// The 4440 importer with version 3 server metadata wrote Time + delay
// for pending ticks but left every column's clock at zero. Even before
// the first game tick, normal startup admitted LevelsStarted and saved a
// higher command counter. Once play has begun the import time is unknown.
void restore_import_clock(gameplay::WorldDump& state) {
    if (!state.time || state.started || !state.tickets.empty() || !state.players.empty() || state.levels.size() != 1)
        return;
    auto& level = state.levels.front();
    if (level.dimension != overworld || level.last_active || !level.presences.empty()) return;
    using Chunk = gameplay::WorldDump::Chunk;
    for (const auto& column : level.chunks)
        if (column != Chunk{column.pos, 0, gameplay::ChunkLevel::unloaded}) return;
    for (auto& column : level.chunks) column.saved_at = state.time;
}

void check_items(const server::Wire& wire, const storage::Recovery& recovery, const gameplay::GameData* game,
                 const std::atomic<bool>* interrupt) {
    // A counter that an item's own damage field cannot hold stays among the
    // components (items::split_damage): a zero on an item that has none, or
    // more than the item's limit. The codec reads the damage apart.
    const auto damage = wire.components().type_id("damage");
    const auto check = [&](ComponentPatch patch) {
        if (std::ranges::contains(patch.added(), damage, &ComponentPatch::Added::type)) {
            std::vector<ComponentPatch::Added> rest;
            for (const auto& entry : patch.added()) if (entry.type != damage) rest.push_back(entry);
            const auto removed = patch.removed();
            patch = ComponentPatch::make(patch.protocol(), std::move(rest), {removed.begin(), removed.end()}, patch.typed());
        }
        if (patch.empty()) return;
        const auto components = wire.components().check(patch, wire.component_context());
        if (!components) throw std::runtime_error("saved item components: " + components.error());
        if (components->typed() != patch.typed()) throw std::runtime_error("saved item fields differ from components");
    };
    const auto& state = recovery.checkpoint.state;
    for (const auto& level : state.levels) {
        for (const auto& [_, be] : level.block_entities) {
            runtime::poll(interrupt);
            check(be.components);
            for (const auto& stack : be.slots) check(stack.components);
        }
        for (const auto& entity : level.entities) {
            runtime::poll(interrupt);
            check(entity.saved_stack().components);
            if (entity.kind == gameplay::EntityKind::ender_pearl && entity.ender_pearl().thrown)
                check(entity.ender_pearl().thrown->projectile.components);
            if (entity.kind == gameplay::EntityKind::experience_bottle && entity.experience_bottle().thrown)
                check(entity.experience_bottle().thrown->projectile.components);
            if (entity.kind == gameplay::EntityKind::egg && entity.egg().thrown)
                check(entity.egg().thrown->projectile.components);
            if (entity.kind == gameplay::EntityKind::snowball && entity.snowball().thrown)
                check(entity.snowball().thrown->projectile.components);
            if (entity.kind != gameplay::EntityKind::arrow || !entity.arrow().shot) continue;
            // A carried projectile is separate from the legacy item slot.
            // Check even sleeping arrows before advancing the log.
            const auto& shot = *entity.arrow().shot;
            if (shot.projectile.empty()) continue;
            check(shot.projectile.components);
            if (!game || !game->arrow_effects_of) throw std::runtime_error("saved arrow requires its ammunition decoder");
            // What it carries need not be ammunition, nor agree with who may
            // pick it up: a dispenser, a charged crossbow and a summon launch
            // any stack, and the rules then give it no effect.
        }
    }
    for (const auto& player : state.players) {
        check(player.cursor.components);
        for (const auto& pearl : player.pearls) check(pearl.projectile.components);
        for (const auto& stack : player.slots) check(stack.components);
        for (const auto& stack : player.ender) check(stack.components);
        for (const auto& stack : player.extra_equipment) check(stack.components);
    }
    for (const auto& input : recovery.inputs)
        for (const auto& command : input.commands)
            contracts::visit([&](const auto& body) {
                if constexpr (requires { body.stack.components; }) check(body.stack.components);
            }, command.body);
}

// Whether a second copy of this world fits into the free memory. The world is
// part of what the process holds now; decoding and the terrain programs take
// some more. A check that would push the server out of memory does more harm
// than an unchecked save.
bool room_for_copy() {
#ifdef __linux__
    const auto field = [](const char* file, std::string_view name) -> std::uint64_t {
        std::ifstream in(file);
        for (std::string line; std::getline(in, line);)
            if (line.starts_with(name)) return std::strtoull(line.c_str() + name.size(), nullptr, 10); // KiB
        return 0;
    };
    const auto held = field("/proc/self/status", "VmRSS:");
    const auto free = field("/proc/meminfo", "MemAvailable:");
    return !held || !free || held + (256 << 10) < free;
#else
    return true;
#endif
}
void check_selection(const Config& config, const VersionBundle& bundle, const server::ServerData& data) {
    if (data.experiment() != config.builtin_pack || (data.packs && data.packs->builtin_experiment() != data.experiment()))
        throw std::invalid_argument("built-in pack and prepared data disagree");
    if (!config.builtin_pack.empty() &&
        (config.packs.vanilla_jar.empty() || data.experiment_protocol() != bundle.protocol ||
         data.registry_packets().empty()))
        throw std::invalid_argument("built-in pack requires the matching verified configuration");
}
} // namespace

std::shared_ptr<const server::ServerData> load_world_data(const Config& config) {
    const auto& bundle = config.bundle();
    auto packs = config.packs;
    if (!config.world.empty()) packs.numbered = server::restore_numbered(storage::PosixFilesystem(), config.world);
    auto loaded = config.builtin_pack.empty() ? server::load_server_data(bundle, packs)
        : server::load_experimental_server_data(bundle, packs, config.builtin_pack);
    if (!loaded) throw std::runtime_error("data packs: " + loaded.error());
    return std::make_shared<server::ServerData>(std::move(*loaded));
}

static std::int32_t tree_top(const Config& config, const gameplay::FlatTree& tree) {
    if (!tree.varies()) return config.floor_y + tree.height + 1;
    auto grove = gameplay::FlatGrove::compile(config.bundle(), config.flat_layers, tree, config.seed);
    if (!grove) throw std::invalid_argument(grove.error());
    if (!tree.in_square && !tree.rarity) return config.floor_y + grove->height({0, 0}) + 1;
    // A nearby tree can reach the origin even if its trunk is elsewhere.
    auto top = config.floor_y;
    for (const auto& [p, state] : grove->column({}))
        if (!p.x && !p.z) top = std::max(top, p.y);
    return top;
}

static std::optional<std::int32_t> spatial_surface(const VersionBundle& bundle, const gameplay::Terrain::Cells& cells) {
    for (int y = bundle.world.height - 1; y >= 0; --y) {
        if (cells[256 * y] == 0) continue;
        if (y + 2 >= bundle.world.height) break;
        return bundle.world.min_y + y;
    }
    return {};
}

static std::optional<std::int32_t> spatial_surface(const VersionBundle& bundle, const gameplay::Terrain& terrain) {
    return spatial_surface(bundle, terrain.column({}));
}

// The search samples immutable columns. A probe must not create a ticket,
// populate the region or consume a generated column's pending fluid ticks.
static BlockPos initial_spawn(const VersionBundle& bundle, const gameplay::Terrain& terrain, ChunkPos center,
                              const gameplay::Terrain::Cells& zero) {
    enum class Surface { pass, block, stand };
    std::vector<Surface> kinds;
    kinds.reserve(terrain.palette().size());
    for (auto state : terrain.palette()) {
        if (!gameplay::motion_blocking(state)) {
            kinds.push_back(Surface::pass);
            continue;
        }
        const auto id = gameplay::physics::registry_state_of(state);
        const bool floor = id && gameplay::registry::face_covered(*id, Direction::up) &&
                           !gameplay::waterlogged_block(state);
        kinds.push_back(floor ? Surface::stand : Surface::block);
    }
    const auto inspect = [&](int dx, int dz) -> std::optional<BlockPos> {
        const ChunkPos pos{center.x + dx, center.z + dz};
        if (!within_border(BlockPos{pos.x * 16, 0, pos.z * 16})) return {};
        gameplay::Terrain::Cells local;
        if (pos != ChunkPos{}) local = terrain.column(pos);
        const auto& cells = pos == ChunkPos{} ? zero : local;
        // The X coordinate advances after all sixteen Z positions.
        for (int x = 0; x < 16; ++x) for (int z = 0; z < 16; ++z) {
            for (int i = bundle.world.height - 1; i >= 0; --i) {
                const auto kind = kinds[cells[i * 256 + z * 16 + x]];
                if (kind == Surface::pass) continue;
                if (kind == Surface::stand)
                    return BlockPos{pos.x * 16 + x, bundle.world.min_y + i, pos.z * 16 + z};
                break;
            }
        }
        return {};
    };
    if (auto found = inspect(0, 0)) return *found;
    // Sweep each square clockwise from the east edge. Stop after the
    // fifth ring, even if a more distant island has a usable surface.
    for (int r = 1; r <= 5; ++r) {
        for (int n = 1 - r; n <= r; ++n) if (auto site = inspect(r, n)) return *site;
        for (int n = 1 - r; n <= r; ++n) if (auto site = inspect(-n, r)) return *site;
        for (int n = 1 - r; n <= r; ++n) if (auto site = inspect(-r, -n)) return *site;
        for (int n = 1 - r; n <= r; ++n) if (auto site = inspect(n, -r)) return *site;
    }
    // Empty and submerged columns retain the initial feet height 64,
    // irrespective of the configured generator sea level.
    return {center.x * 16 + 8, 63, center.z * 16 + 8};
}

// A compact spatial index must materialize its columns before ordinary
// checkpoint validation and journal replay. Resolve its source from the
// header, even if launch options no longer request compact saves.
std::expected<gameplay::Terrain::Handle, std::string> World::recover_terrain(const storage::Checkpoint& header) {
    const auto it = header.extras.find(metadata);
    if (it == header.extras.end() || header.bundle_id != bundle_.id || header.rules_id != bundle_.rules->id ||
        config_.flat_type || config_.explicit_floor)
        return std::unexpected("spatial recovery needs the original world settings and data packs");
    protocol::Reader r(it->second);
    auto version = r.varint();
    auto revision = server::GeneratorRevision::original;
    if (!read_revision(r, version, revision, config_.newest_generator)) return std::unexpected("unknown generator revision");
    bool staged{};
    if (version == 26) {
        const auto settings = read_structure_prefix(r, &staged);
        if (bundle_.rules->id != portal_rules || !settings || !fits_generator(*settings, true, {}))
            return std::unexpected("invalid structure prefix in spatial source");
        version = r.varint();
    }
    const bool populated = version == 25;
    if (populated) {
        if (bundle_.rules->id != portal_rules) return std::unexpected("spatial populations require v15");
        version = r.varint();
    }
    if (version == 24) {
        if (bundle_.rules->id != portal_rules) return std::unexpected("bonus chest metadata requires v15");
        version = r.varint();
    }
    if (version == 23) {
        const auto angle = r.f32();
        if (bundle_.rules->id != portal_rules || !angle || !std::isfinite(*angle))
            return std::unexpected("invalid independent spatial spawn");
        version = r.varint();
    }
    if (version != 15 && version != 16 && version != 22)
        return std::unexpected("missing spatial world settings");
    const auto name = r.string(256);
    const auto record = r.varint();
    const bool selected = name && server::builtin_world_preset(*name) && record == 7;
    if (!name || !config_.preset_source(*name) || (server::builtin_world_preset(*name) && version != 22) ||
        (!config_.density_preset.empty() && config_.density_preset != *name) || (!selected && record != 4))
        return std::unexpected("inconsistent spatial preset");
    // These are validated as part of the complete server record in restore().
    if (!r.i32() || !r.i32() || !r.i32() || !r.i32() || !r.i64() || !r.i32())
        return std::unexpected("truncated spatial world settings");
    const auto fingerprint = r.string(64);
    if (!fingerprint || *fingerprint == "none" || r.boolean() != true)
        return std::unexpected("invalid spatial world settings");
    // Spatial worlds use the existing experiment record with an empty
    // flat profile. Resolve this before materializing omitted columns.
    if (selected) {
        if (r.varint() != 0 || r.string(64) != "minecraft:plains")
            return std::unexpected("unexpected flat generator in spatial experiment");
        const auto flag = r.string(64);
        if (!flag || !server::world_experiment(*flag) ||
            (!config_.builtin_pack.empty() && !data::same_experiments(config_.builtin_pack, *flag)))
            return std::unexpected("wrong experimental data pack for spatial recovery");
        config_.builtin_pack = *flag;
    }
    if (r.remaining() || (!selected && !config_.builtin_pack.empty()))
        return std::unexpected("invalid spatial experiment metadata");
    recover_selection(*fingerprint);
    if (!data_) {
        loaded_ = load_world_data(config_);
        data_ = loaded_.get();
    }
    check_selection(config_, bundle_, *data_);
    if (!data_->packs || *fingerprint != data_->fingerprint())
        return std::unexpected("spatial terrain requires its original data packs");
    const auto ties = version == 22 ? gameplay::ClimateTies::column : gameplay::ClimateTies::declaration;
    // A fixed-plains profile needs climate and carver data even when
    // it has no per-section biome grid. Keep the grid check independent.
    const bool definitions = version != 15 || bundle_.rules->id == portal_rules;
    auto resolved = read_terrain({*name, header.seed, definitions, staged, config_.omit_pristine_columns, ties, revision});
    if (resolved && staged_structures(*resolved) != staged)
        return std::unexpected("saved spatial structure stage is missing");
    if (resolved && populated && !(*resolved)->has_population())
        return std::unexpected("missing spatial population tables");
    if (resolved && ((version != 15) != static_cast<bool>((*resolved)->biomes()) ||
                     ((*resolved)->biomes() && (*resolved)->biomes()->climate_ties() != ties)))
        return std::unexpected("saved spatial biome source is missing");
    if (resolved) terrain_ = *resolved;
    return resolved;
}

std::expected<gameplay::Terrain::Handle, std::string> World::read_terrain(Recipe recipe) {
    // The compact fixed-biome profile has no tie-breaker field.
    if (shared_ && shared_->terrain && !shared_->terrain->biomes()) recipe.ties = shared_->recipe.ties;
    recipe_ = std::move(recipe);
    if (shared_ && shared_->terrain && shared_->recipe == recipe_) return shared_->terrain;
    const data::DataPacks::ObserveTags observe(*data_->packs, generator_tags_);
    auto result = server::read_spatial_preset(bundle_, *data_->packs, recipe_.preset, recipe_.seed, recipe_.definitions, recipe_.ties,
                                              recipe_.staged, recipe_.revision);
    if (result && recipe_.cached) *result = gameplay::Terrain::cache_columns(std::move(*result));
    return result;
}

// A compact column can need its source before restore() sees the
// checkpoint. A retry on the fallback can select a different stack.
void World::recover_selection(const std::string& fingerprint) {
    if (!directory_ || (data_ && !loaded_)) return;
    if (loaded_ && loaded_->fingerprint() == fingerprint) return;
    terrain_.reset();
    generator_tags_.clear();
    data_ = nullptr;
    loaded_.reset();
    auto saved = server::restore_pack_list(bundle_, fs_, config_.world, fingerprint, launch_.packs);
    config_.packs = std::move(saved.options);
    disabled_packs_ = std::move(saved.disabled);
}

std::shared_ptr<const World::Generators> World::generators() const {
    const auto now = options(); // makes those that no engine needed yet
    return std::make_shared<const Generators>(config_.seed, recipe_, terrain_, structures_, config_.flat_layers, config_.flat_biome,
                                              revision_, programs_, now.generator, now.templates, surface_,
                                              density_preset_, flat_tree_);
}

// Like spatial terrain, an omitted structure is authenticated before
// journal replay. Do not replace the operator's launch options here. The
// ordinary restore path checks them against the complete recovered world.
std::expected<gameplay::StructureProgram::Handle, std::string> World::recover_structures(
    const storage::Checkpoint& header) {
    const auto it = header.extras.find(metadata);
    if (it == header.extras.end() || header.bundle_id != bundle_.id || header.rules_id != portal_rules ||
        bundle_.rules->id != portal_rules || config_.packs.packs.empty() || !config_.builtin_pack.empty())
        return std::unexpected("compact structures require the original external world settings");
    protocol::Reader r(it->second);
    auto prefix = r.varint();
    auto revision = server::GeneratorRevision::original;
    if (!read_revision(r, prefix, revision, config_.newest_generator)) return std::unexpected("unknown generator revision");
    if (prefix != 26) return std::unexpected("missing compact structure source");
    const auto settings = read_structure_prefix(r);
    if (!settings || !settings->generate || settings->inherit_flat || settings->flat_sets.empty())
        return std::unexpected("invalid compact structure selection");
    auto v = r.varint();
    if (v == 17) v = r.varint();
    if (v == 13) {
        const auto angle = r.f32();
        if (!angle || !std::isfinite(*angle)) return std::unexpected("invalid structure spawn angle");
        v = r.varint();
    }
    const auto floor = r.i32();
    if ((v != 5 && v != 6) || !floor || !r.raw(24)) // spawn XYZ, admission and ticket counters
        return std::unexpected("compact structures need explicit flat layers");
    const auto identity = r.string(64);
    if (!identity || identity->empty() || *identity == "none" || r.boolean() != true)
        return std::unexpected("invalid structure source identity");
    const auto count = r.length(bundle_.world.height, 2);
    if (!count || !*count) return std::unexpected("missing structure layers");
    gameplay::FlatLayers layers;
    for (std::size_t i = 0; i < *count; ++i) {
        auto name = r.string(64);
        const auto height = r.varint();
        if (!name || !height) return std::unexpected("invalid structure layer");
        layers.push_back({std::move(*name), *height});
    }
    std::string biome = "minecraft:plains";
    if (v == 6) {
        auto name = r.string(64);
        if (!name || !known_flat_biome(bundle_, *name)) return std::unexpected("invalid structure biome");
        biome = std::move(*name);
    }
    auto states = gameplay::expand_flat_layers(bundle_, layers);
    if (r.remaining() || !states || *floor != bundle_.world.min_y + static_cast<std::int32_t>(states->size()) - 1)
        return std::unexpected("inconsistent compact structure profile");
    recover_selection(*identity);
    if (!data_) {
        loaded_ = load_world_data(config_);
        data_ = loaded_.get();
    }
    check_selection(config_, bundle_, *data_);
    if (!data_->packs || *identity != data_->fingerprint())
        return std::unexpected("compact structures require the original data packs");
    if (shared_ && shared_->seed == header.seed && shared_->revision == revision && shared_->structures == *settings &&
        shared_->layers == layers && shared_->biome == biome && shared_->programs.front())
        return shared_->programs.front();
    return server::flat_structure_program(bundle_, header.seed, *data_->packs, biome, *floor + 1,
                                          settings->flat_sets, layers, revision);
}

void World::select_data(gameplay::ClimateTies ties, bool stage_structures) {
    if (!data_) {
        // Reading the data validates the options as a whole. The preset has
        // already moved to its own member, for a new and a saved world. A
        // saved height-only preset has become layers, which are compared below.
        auto named = config_;
        if (named.density_preset.empty() && named.flat_layers.empty()) named.density_preset = density_preset_;
        loaded_ = load_world_data(named);
        data_ = loaded_.get();
    }
    check_selection(config_, bundle_, *data_);
    if (!density_preset_.empty()) {
        if (!data_->packs || !config_.preset_source(density_preset_))
            throw std::invalid_argument("a density preset requires its original data sources");
        if (terrain_) {
            if (!terrain_->matches(bundle_, config_.seed) || !config_.flat_layers.empty())
                throw std::runtime_error("invalid recovered terrain source");
            return;
        }
        if (shared_ && shared_->preset == density_preset_ && shared_->layers == config_.flat_layers) {
            if (shared_->terrain) {
                auto terrain = read_terrain({density_preset_, config_.seed, true, stage_structures, config_.omit_pristine_columns,
                                             ties, revision_});
                if (!terrain) throw std::invalid_argument(terrain.error());
                terrain_ = std::move(*terrain);
            } else config_.flat_type = true;
            return;
        }
        auto layers = server::read_density_preset(bundle_, *data_->packs, density_preset_);
        if (layers) {
            if (!config_.flat_layers.empty() && *layers != config_.flat_layers)
                throw std::runtime_error("density preset disagrees with saved terrain");
            config_.flat_type = true;
            config_.flat_layers = std::move(*layers);
        } else {
            if (!config_.flat_layers.empty()) throw std::invalid_argument(layers.error());
            auto terrain = read_terrain({density_preset_, config_.seed, true, stage_structures, config_.omit_pristine_columns, ties,
                                         revision_});
            if (!terrain) throw std::invalid_argument(layers.error() + " / " + terrain.error());
            terrain_ = std::move(*terrain);
        }
    }
    if (config_.flat_features) {
        if (!data_->packs || config_.packs.packs.empty() || !config_.builtin_pack.empty())
            throw std::invalid_argument("flat trees require the selected data pack");
        if (shared_ && shared_->tree && shared_->biome == config_.flat_biome) {
            flat_tree_ = shared_->tree;
            return;
        }
        auto tree = server::read_flat_tree(*data_->packs, config_.flat_biome);
        if (!tree) throw std::invalid_argument(tree.error());
        flat_tree_ = std::move(*tree);
    }
}

void World::select_structures(std::string_view fingerprint) {
    if (!structures_.generate) return;
    const bool same = shared_ && shared_->terrain == terrain_ && shared_->seed == config_.seed && shared_->revision == revision_ &&
                      shared_->structures == structures_;
    if (terrain_) {
        if (structures_.inherit_flat || !structures_.flat_sets.empty() || density_preset_.empty() ||
            (server::builtin_world_preset(density_preset_) ? !config_.preset_source(density_preset_) :
             !config_.packs.vanilla_jar.empty() || config_.packs.packs.size() != 1) || bonus_chest_ ||
            !data_->packs || fingerprint == "none" || fingerprint != data_->fingerprint())
            throw std::invalid_argument("spatial structures require their original generator resources");
        if (same) {
            programs_ = shared_->programs;
            return;
        }
        const data::DataPacks::ObserveTags observe(*data_->packs, generator_tags_);
        gameplay::StructurePrograms selected;
        for (auto level : contracts::level_order) {
            const auto* field = terrain_->select(level);
            if (!field) continue;
            if (field->structures()) {
                selected[static_cast<std::size_t>(level)] = field->structures();
                continue;
            }
            auto pass = server::spatial_structure_program(bundle_, config_.seed, *data_->packs, terrain_, level, revision_);
            if (!pass) throw std::invalid_argument(pass.error());
            selected[static_cast<std::size_t>(level)] = std::move(*pass);
        }
        programs_ = std::move(selected);
        return;
    }
    if (structures_.inherit_flat || structures_.flat_sets.empty() || !density_preset_.empty() ||
        config_.flat_layers.empty() || config_.flat_features || config_.void_preset || terrain_ || bonus_chest_ ||
        !data_->packs || config_.packs.packs.empty() || fingerprint == "none" || fingerprint != data_->fingerprint())
        throw std::invalid_argument("structure generation requires the original flat layers, sets and external pack");
    if (same && shared_->layers == config_.flat_layers && shared_->biome == config_.flat_biome) {
        programs_ = shared_->programs;
        return;
    }
    const data::DataPacks::ObserveTags observe(*data_->packs, generator_tags_);
    auto selected = server::flat_structure_program(bundle_, config_.seed, *data_->packs, config_.flat_biome,
        flat_surface(bundle_, config_.flat_layers) + 1, structures_.flat_sets, config_.flat_layers, revision_);
    if (!selected) throw std::invalid_argument(selected.error());
    programs_.front() = std::move(*selected);
}

runtime::EngineOptions World::options() const {
    runtime::EngineOptions result;
    result.interrupt = interrupt_;
    result.data = data_->game;
    if (shared_) {
        // Both come from the same data packs, and the first also from the
        // terrain and the seed.
        if (!generator_ && shared_->terrain == terrain_ && shared_->seed == config_.seed) generator_ = shared_->generator;
        if (!template_host_) template_host_ = shared_->templates;
    }
    result.store_number = server::storage_edit::assign;
    result.block_interpreter = server::command_interpreter(*data_);
    result.load_entity = server::entity_loader(*data_);
    if (!generator_ && data_->packs && bundle_.rules->id == portal_rules)
        generator_ = server::world_generator(bundle_, *data_->packs, terrain_, config_.seed);
    result.generator = generator_;
    if (!template_host_ && bundle_.rules->id == portal_rules)
        template_host_ = server::template_host(bundle_, data_->packs ? &*data_->packs : nullptr, data_->components, data_->game);
    result.templates = template_host_;
    result.flat_tree = flat_tree_;
    result.structure_programs = programs_;
    result.native_plains_habitat = config_.passive_spawning.value_or(false);
    result.flat_biome = config_.flat_biome;
    // Older histories never use the saved spawn for item transfers.
    // They may still need a read-only export of an unplayable world.
    if (bundle_.rules->id == contracts::portal_rules) {
        result.overworld_spawn = spawn_;
        result.overworld_spawn_angle = spawn_angle_;
    }
    result.chunk_lifecycle = lifecycle_;
    if (terrain_) {
        result.terrain = terrain_;
        bind_stages(result);
    }
    else if (!config_.flat_layers.empty()) result.flat_layers = config_.flat_layers;
    else if (config_.void_preset) result.void_start_platform = config_.void_preset->start_platform;
    else result.overworld_floor_y = config_.floor_y;
    return result;
}

std::optional<storage::FlatColumns> World::column_template() const {
    if (!config_.omit_pristine_columns) return std::nullopt;
    // Use exactly the generator selected for this world, including
    // layers restored from disk when the operator omitted the preset.
    auto generator = options();
    return storage::FlatColumns{generator.overworld_floor_y, std::move(generator.flat_layers),
                                generator.void_start_platform, std::move(generator.flat_tree), std::move(generator.terrain),
                                terrain_ ? nullptr : programs_.front()};
}

World::World(const Config& config, Open mode) : World(config, mode, nullptr) {}
World::World(const Config& config, const server::ServerData& data, Open mode) : World(config, mode, &data) {}

World World::open(const Config& config, Open mode, const server::ServerData* data) {
    std::string refused;
    try {
        return World(config, mode, data);
    } catch (const RefusedCheckpoint& e) {
        refused = e.what();
    }
    try {
        return World(config, mode, data, refused);
    } catch (const std::exception& e) {
        throw std::runtime_error(std::format("{}; the previous checkpoint does not open either: {}", refused, e.what()));
    }
}

World::World(Probe, const Config& config, const server::ServerData& data)
    : config_(config), launch_(config), bundle_(config_.bundle()), data_(&data), spawn_{0, config_.floor_y, 0}, probe_(true) {}

storage::MakeGenerationCheck World::generation_check(const Config& config, const server::ServerData& data,
                                                     std::shared_ptr<const server::ServerData> loaded,
                                                     std::shared_ptr<const Generators> shared,
                                                     std::shared_ptr<Handover> handover) {
    auto settings = config;
    settings.world.clear(); // nothing here may touch the live directory
    return [settings = std::move(settings), &data, loaded = std::move(loaded), shared = std::move(shared), handover = std::move(handover)] {
        const bool replaces = handover && handover->wanted;
        if (!replaces && !(room_for_check ? room_for_check() : room_for_copy())) throw std::bad_alloc();
        const std::shared_ptr<World> probe(new World(Probe{}, settings, data));
        probe->shared_ = shared;
        return storage::GenerationCheck{
            [probe](const auto& header) { return probe->recover_terrain(header); },
            [probe](const auto& header) { return probe->recover_structures(header); },
            [probe, replaces, handover](storage::Checkpoint checkpoint) -> storage::Status {
                storage::Recovery recovery;
                recovery.checkpoint = std::move(checkpoint);
                probe->restore(recovery, true);
                if (replaces) handover->engine = std::move(probe->engine_);
                return {};
            },
            [probe](const std::atomic<bool>& stop) { probe->interrupt_ = &stop; }};
    };
}

void World::report_checks() {
    if (!directory_ || (writer_ && writer_->busy())) return;
    while (auto report = directory_->next_report()) {
        if (!report->trusted)
            std::cerr << std::format("world save: the save at tick {} {}: {}. A start would use {} and the log since then.\n",
                                     report->tick, report->refused ? "cannot be used" : "was not checked", report->reason,
                                     report->fallback);
        checked_ = std::move(report);
    }
    if (auto error = directory_->take_switch_error(); !error.empty())
        std::cerr << "world save: could not advance the fallback (" << error << ")\n";
}

void World::finish_check() {
    finish_save();
    if (writer_) require(writer_->settle_log());
    if (directory_) directory_->finish_check();
    report_checks();
}

World::World(const Config& config, Open mode, const server::ServerData* data, std::string_view refused)
    : config_(config), launch_(config), bundle_(config_.bundle()), data_(data), spawn_{0, config_.floor_y, 0},
      fell_back_(!refused.empty()) {
    // An internal generation check has no directory. Only a live open
    // needs a destination for the new world's persistent players.
    if (config_.survival_defaults && config_.world.empty())
        throw std::invalid_argument("player-rules=survival requires world-directory or --world");
    if (!config_.autosave || !config_.sync)
        throw std::invalid_argument("save and log sync intervals must be positive");
    const bool saved = !config_.world.empty() && fs_.exists(config_.world / "manifest");
    if (mode == Open::existing && !saved) throw std::invalid_argument("a saved --world is required");
    if (!config_.world.empty()) {
        check_directory(config_.world, false);
        directory_ = std::make_unique<storage::WorldDirectory>(fs_, config_.world, std::string(bundle_.id),
                                                                std::string(bundle_.rules->id), config_.entity_namespace,
                                                                config_.player_rules ? storage::WalMode::prefixes
                                                                                     : storage::WalMode::ordinary);
    }
    if (saved) {
        auto recovered = directory_->recover([this](const auto& header) { return recover_terrain(header); }, config_.sync,
                                             [this](const auto& header) { return recover_structures(header); }, refused);
        if (!recovered) throw std::runtime_error(recovered.error());
        if (!*recovered) throw std::runtime_error("saved world disappeared during startup");
        try {
            restore(**recovered, mode != Open::existing);
        } catch (const RefusedCheckpoint&) {
            throw;
        } catch (const std::bad_alloc&) {
            throw;
        } catch (const std::system_error&) {
            throw;
        } catch (const std::exception& e) {
            // The program that wrote it could not open it either.
            if ((*recovered)->unreadable) throw RefusedCheckpoint(e.what());
            throw;
        }
    } else {
        creating_ = directory_ != nullptr;
        config_.packs = server::find_packs(bundle_, config_.packs);
        config_.apply_survival_defaults();
        if (config_.host_rules.hardcore) config_.difficulty = max_difficulty;
        density_preset_.swap(config_.density_preset);
        if (bundle_.rules->id == portal_rules) revision_ = config_.newest_generator;
        select_data(gameplay::ClimateTies::column, config_.generate_structures.value_or(false));
        if (config_.passive_spawning.value_or(false) && !density_preset_.empty() &&
            (!terrain_ || !terrain_->has_population()))
            throw std::invalid_argument("this density preset has no spatial population tables");
        if (terrain_) {
            const auto zero = terrain_->column({});
            const auto surface = surface_ = spatial_surface(bundle_, zero);
            config_.floor_y = surface.value_or(bundle_.world.min_y);
            if (const auto center = terrain_->initial_spawn_chunk()) {
                spawn_ = initial_spawn(bundle_, *terrain_, *center, zero);
                independent_spawn_ = !surface || spawn_ != BlockPos{0, config_.floor_y, 0};
            } else if (surface) spawn_.y = *surface;
            else throw std::invalid_argument("spatial terrain needs a solid surface and two free spawn cells");
        } else if (config_.void_preset) {
            config_.floor_y = bundle_.world.min_y + (config_.void_preset->start_platform ? 3 : -1);
            const auto origin = config_.void_preset->start_platform ? 0 : 8;
            spawn_ = {origin, config_.floor_y, origin};
        } else if (!config_.flat_layers.empty()) {
            config_.floor_y = flat_surface(bundle_, config_.flat_layers);
            spawn_.y = flat_tree_ ? tree_top(config_, *flat_tree_) : config_.floor_y;
        }
        gameplay::WorldDump state{};
        state.next_entity_id = 1;
        state.entity_namespace = config_.entity_namespace;
        state.spawn_monsters = config_.spawn_monsters.value_or(false);
        state.spawn_water_ambient = config_.spawn_water_ambient.value_or(false);
        // Part of the first checkpoint: a crash before the first tick must
        // not leave an ordinary world.
        if (bundle_.rules->id == portal_rules) state.host_rules = config_.host_rules;
        if (state.host_rules.hardcore) state.difficulty = contracts::max_difficulty;
        for (const auto& [name, value] : config_.rules)
            gameplay::set_game_rule(bundle_, state.game_rules, {name, value});
        bonus_chest_ = config_.bonus_chest.value_or(false);
        structures_ = {config_.generate_structures.value_or(false), false, config_.structure_sets,
                       config_.scalar_structure_set};
        select_structures(data_->fingerprint());
        if (!terrain_ && !programs_.front()) revision_ = server::GeneratorRevision::original;
        if (bonus_chest_) {
            // Identically seeded fresh worlds may have different chest
            // locations and loot. Only the saved layout is authoritative.
            std::random_device entropy;
            const auto high = static_cast<std::uint64_t>(entropy()) << 32;
            const auto low = static_cast<std::uint32_t>(entropy());
            state = runtime::with_bonus_chest(bundle_, config_.seed, options(), state,
                                              std::bit_cast<std::int64_t>(high | low));
        }
        engine_ = runtime::server_engine_factory()(bundle_, config_.seed, options(), &state);
    }
    if (saved && mode != Open::existing) adopt_packs();
    shared_home_ = engine_->globals().world_spawn;
    prepared_ = mode != Open::existing;
    if (mode == Open::play) start();
}

std::int64_t World::hashed_seed() const {
    // Recovery can select a different seed from the launch options.
    return server::hashed_world_seed(config_.seed);
}

void World::restore(storage::Recovery& recovery, bool play) {
    for (const auto& note : recovery.notes) std::cerr << "world recovery: " << note << '\n';
    // The engines cap old checkpoints and reject oversized rule writes
    // during replay. Leave the journal and its admission numbers intact.
    const auto& saved = recovery.checkpoint.state;
    for (const auto& [name, value] : saved.game_rules)
        if (const auto limit = gameplay::rule_work_limit(name); value > limit)
            std::cerr << std::format("world recovery: limiting {} from {} to {}\n", name, value, limit);
    const auto updates = [](const HostRules& rules) {
        if (const auto used = gameplay::limited_updates(rules); used != rules)
            std::cerr << std::format("world recovery: using max-chained-neighbor-updates={} for {}\n", used.chain, rules.chain);
    };
    updates(saved.host_rules);
    for (const auto& input : recovery.inputs)
        for (const auto& cmd : input.commands) {
            if (const auto* rule = contracts::get_if<SetGameRule>(&cmd.body); rule && rule->value > gameplay::rule_work_limit(rule->name))
                std::cerr << std::format("world recovery: ignoring {} {} at tick {} (Circuit limit {})\n",
                                         rule->name, rule->value, input.tick, gameplay::rule_work_limit(rule->name));
            if (const auto* host = contracts::get_if<SetHostRules>(&cmd.body)) updates(host->rules);
        }
    config_.seed = recovery.checkpoint.seed;
    extras_ = std::move(recovery.checkpoint.extras);
    // A world is made hardcore or not. The setting counts for a new one.
    const bool hard = recovery.checkpoint.state.host_rules.hardcore;
    if (play && !probe_ && config_.host_rules.hardcore && !hard) std::cerr << "This world stays without hardcore, as it was made.\n";
    config_.host_rules.hardcore = hard;
    if (hard) config_.difficulty = max_difficulty;
    std::uint64_t admission = 1;
    std::string fingerprint = "none";
    std::string experiment;
    std::int32_t rarity{}, attempts{1};
    bool weighted_count = false;
    auto ties = gameplay::ClimateTies::declaration;
    bool trees = false, blob = false, varied = false, scattered = false, spatial = false, sampled_biomes = false;
    bool habitat = false, populated = false, staged = false;
    std::string biome = "minecraft:plains";
    gameplay::FlatLayers layers;
    std::optional<gameplay::VoidPreset> empty;
    lifecycle_ = runtime::ChunkLifecycle::legacy;
    if (const auto it = extras_.find(metadata); it != extras_.end()) {
        protocol::Reader r(it->second);
        auto v = r.varint();
        if (!read_revision(r, v, revision_, config_.newest_generator) ||
            (revision_ != server::GeneratorRevision::original && bundle_.rules->id != portal_rules))
            throw std::runtime_error("unknown generator revision");
        if (v == 26) {
            auto settings = read_structure_prefix(r, &staged);
            if (bundle_.rules->id != portal_rules || !settings)
                throw std::runtime_error("invalid structure selection");
            structures_ = std::move(*settings);
            v = r.varint();
        }
        if (v == 25) {
            if (bundle_.rules->id != portal_rules) throw std::runtime_error("spatial populations require v15");
            populated = true;
            v = r.varint();
        }
        if (v == 24) {
            if (bundle_.rules->id != portal_rules) throw std::runtime_error("bonus chest metadata requires v15");
            bonus_chest_ = true;
            v = r.varint();
        }
        if (v == 23) {
            const auto angle = r.f32();
            v = r.varint();
            if (bundle_.rules->id != portal_rules || !angle || !std::isfinite(*angle) || !v || *v == 17)
                throw std::runtime_error("invalid saved independent spawn");
            independent_spawn_ = true;
            spawn_angle_ = *angle;
        }
        if (populated && v != 15 && v != 16 && v != 22)
            throw std::runtime_error("spatial populations require spatial terrain");
        if (v && *v == 17) {
            habitat = true;
            v = r.varint();
            if (!v || (*v != 4 && *v != 5) || bundle_.rules->id != contracts::portal_rules ||
                !config_.packs.packs.empty())
                throw std::runtime_error("invalid saved passive spawning mode");
        }
        if (v && (*v == 20 || *v == 21)) {
            weighted_count = *v == 21;
            const auto n = r.varint();
            if (!n || *n < 0 || (!weighted_count && *n == 1) || *n > gameplay::FlatTree::max_attempts)
                throw std::runtime_error("invalid saved tree count");
            attempts = *n;
            v = r.varint();
        } else if (v && *v == 19) {
            const auto chance = r.varint();
            if (!chance || *chance < 1) throw std::runtime_error("invalid saved tree rarity");
            rarity = *chance;
            v = r.varint();
        }
        if (v && *v == 18) {
            blob = true;
            v = r.varint();
        }
        if (v && (*v == 14 || *v == 15 || *v == 16 || *v == 22)) {
            sampled_biomes = *v == 16 || *v == 22;
            if (*v == 22) ties = gameplay::ClimateTies::column;
            spatial = *v != 14;
            auto preset = r.string(256);
            v = r.varint();
            if (!preset || !config_.preset_source(*preset) ||
                (server::builtin_world_preset(*preset) && ties != gameplay::ClimateTies::column) ||
                !v || (*v != (spatial ? 4 : 5) && !(*v == 7 && server::builtin_world_preset(*preset))))
                throw std::runtime_error("invalid saved density preset");
            density_preset_ = std::move(*preset);
        } else if (v && *v == 13) {
            const auto angle = r.f32();
            v = r.varint();
            if (independent_spawn_ || !angle || !std::isfinite(*angle) || !std::bit_cast<std::uint32_t>(*angle) ||
                !v || *v < 4 || *v > 12 || ((*v == 8 || *v == 9) && *angle != 0.f))
                throw std::runtime_error("invalid saved spawn angle");
            spawn_angle_ = *angle;
        }
        const auto floor = r.i32(), x = r.i32(), y = r.i32(), z = r.i32();
        const auto counter = r.i64();
        const auto ticket = r.i32();
        if (!v || *v < 1 || *v > 12 || !floor || !x || !y || !z || !counter || *counter < 1 || !ticket || *ticket < 2)
            throw std::runtime_error("invalid server metadata");
        if (*v == 8 || *v == 9) {
            const auto ground = bundle_.world.min_y + (*v == 9 ? 3 : -1);
            if (*floor != ground || *y != ground || !within_border(BlockPos{*x, *y, *z}))
                throw std::runtime_error("invalid empty world bounds");
        } else if (!bundle_.world.contains_y(*floor)) {
            throw std::runtime_error("invalid server metadata");
        }
        if (*v >= 2) {
            auto saved = r.string(64);
            if (!saved) throw std::runtime_error("invalid saved data fingerprint");
            fingerprint = std::move(*saved);
        }
        typed_ = *v >= 3;
        if (*v >= 4) {
            const auto typed = r.boolean();
            if (!typed) throw std::runtime_error("invalid saved ticket metadata");
            typed_ = *typed;
            lifecycle_ = runtime::ChunkLifecycle::live;
        }
        if (bonus_chest_ && (!typed_ || *v < 4)) throw std::runtime_error("invalid bonus chest history");
        if (habitat && (!typed_ || *x || *z || *y != *floor))
            throw std::runtime_error("invalid saved passive spawning context");
        trees = *v >= 10;
        varied = *v >= 11;
        scattered = *v == 12;
        if ((weighted_count || attempts != 1) && !scattered) throw std::runtime_error("missing saved count scatter");
        if ((blob || rarity) && !varied) throw std::runtime_error("invalid saved seeded tree settings");
        if (*v >= 5) {
            const auto count = r.length(bundle_.world.height, 2);
            if (!count || (!*count && (*v < 7 || trees)) || (*count && (*v == 8 || *v == 9)))
                throw std::runtime_error("invalid saved flat layer count");
            for (std::size_t i = 0; i < *count; ++i) {
                auto block = r.string(64);
                const auto height = r.varint();
                if (!block || !height) throw std::runtime_error("invalid saved flat layer");
                layers.push_back({std::move(*block), *height});
            }
            if (!layers.empty() && flat_surface(bundle_, layers) != *floor)
                throw std::runtime_error("saved flat layers disagree with the surface height");
        }
        if (*v >= 6) {
            auto saved = r.string(64);
            if (!saved || (*v == 6 && *saved == "minecraft:plains") ||
                (*v == 7 && layers.empty() && *saved != "minecraft:plains") ||
                ((*v == 8 || *v == 9) && *saved != "minecraft:the_void") || !known_flat_biome(bundle_, *saved))
                throw std::runtime_error("invalid saved flat biome");
            biome = std::move(*saved);
        }
        if (*v >= 7) {
            auto saved = r.string(64);
            if (!saved || (*v == 7 && saved->empty()) || (trees && !saved->empty()) || !typed_ ||
                (spatial && (!layers.empty() || biome != "minecraft:plains" || !server::world_experiment(*saved))))
                throw std::runtime_error("invalid saved experiment");
            experiment = std::move(*saved);
        }
        if (*v == 8 || *v == 9) {
            const auto structures = r.boolean();
            if (!structures) throw std::runtime_error("invalid empty world settings");
            empty = gameplay::VoidPreset{*structures, *v == 9};
        }
        if (structures_.customized() && (!typed_ || *v < 4 ||
            !fits_generator(structures_, !density_preset_.empty(), empty)))
            throw std::runtime_error("structure selection does not fit the generator");
        if (r.remaining()) throw std::runtime_error("trailing server metadata");
        if (revision_ != server::GeneratorRevision::original && !spatial &&
            (!structures_.generate || structures_.flat_sets.empty()))
            throw std::runtime_error("a generator revision without a generator");
        config_.floor_y = *floor;
        spawn_ = {*x, *y, *z};
        if (independent_spawn_ && ((!trees && density_preset_.empty()) || !typed_ || !within_border(spawn_) ||
                                   !bundle_.world.contains_y(*y) || (!spatial && !bundle_.world.contains_y(*y + 2))))
            throw std::runtime_error("invalid saved independent spawn bounds or generator");
        ticket_ = static_cast<std::uint32_t>(*ticket);
        admission = static_cast<std::uint64_t>(*counter);
        if (*v == 3 && bundle_.data_version == 4440 && admission == 1 && ticket_ == 1000 && recovery.inputs.empty())
            restore_import_clock(recovery.checkpoint.state);
    }
    // Check the world decision before replaying a single command.
    if (config_.bonus_chest.value_or(bonus_chest_) != bonus_chest_)
        throw std::invalid_argument("bonus-chest conflicts with the saved world");
    config_.bonus_chest = bonus_chest_;
    const bool monsters = recovery.checkpoint.state.spawn_monsters;
    if (config_.spawn_monsters.value_or(monsters) != monsters)
        throw std::invalid_argument("spawn-monsters conflicts with the saved world");
    config_.spawn_monsters = monsters;
    const bool fish = recovery.checkpoint.state.spawn_water_ambient;
    if (config_.spawn_water_ambient.value_or(fish) != fish)
        throw std::invalid_argument("spawn-water-ambient conflicts with the saved world");
    config_.spawn_water_ambient = fish;
    if (config_.passive_spawning.value_or(habitat || populated) != (habitat || populated))
        throw std::invalid_argument("experimental-passive-spawning conflicts with the saved world");
    config_.passive_spawning = habitat || populated;
    // Select the generator before replay, including when the first access
    // to a new column exists only in the write-ahead log.
    if (config_.generate_structures.value_or(structures_.generate) != structures_.generate ||
        (config_.flat_type && (config_.structure_sets != structures_.flat_sets || structures_.inherit_flat)))
        throw std::invalid_argument("configured structure sets conflict with the saved world");
    if ((!config_.density_preset.empty() && config_.density_preset != density_preset_) ||
        (!density_preset_.empty() && config_.flat_type) ||
        (config_.flat_type && (config_.flat_layers != layers || config_.flat_biome != biome || config_.void_preset != empty ||
                               config_.flat_features != trees)) ||
        (config_.explicit_floor && (spatial || empty || !layers.empty())))
        throw std::invalid_argument("configured generator conflicts with the saved world");
    config_.density_preset.clear();
    config_.flat_biome = std::move(biome);
    config_.void_preset = empty;
    config_.flat_features = trees;
    config_.flat_type = empty || !layers.empty();
    config_.flat_layers = std::move(layers);
    if (!config_.builtin_pack.empty() && !data::same_experiments(config_.builtin_pack, experiment))
        throw std::invalid_argument("built-in pack conflicts with the saved world");
    config_.builtin_pack = std::move(experiment);
    recover_selection(fingerprint);
    if (staged && (!spatial || density_preset_.empty() || bonus_chest_))
        throw std::runtime_error("a saved structure stage needs a compatible spatial generator");
    select_data(ties, staged);
    if (staged_structures(terrain_) != staged)
        throw std::runtime_error("saved spatial structure stage is missing");
    if (populated && (!terrain_ || !terrain_->has_population()))
        throw std::runtime_error("missing saved biome population tables");
    // A real spawn can exist away from an empty or roof-height origin.
    // In that case only the independent representation may use min_y as
    // the generator reference. Terrain always supplies the actual blocks.
    const auto surface = surface_ = !terrain_ ? std::optional{config_.floor_y} :
        shared_ && shared_->terrain == terrain_ ? shared_->surface : spatial_surface(bundle_, *terrain_);
    if (spatial != static_cast<bool>(terrain_) || sampled_biomes != static_cast<bool>(biomes()) ||
        (biomes() && biomes()->climate_ties() != ties) ||
        (!surface && !independent_spawn_) || config_.floor_y != surface.value_or(bundle_.world.min_y))
        throw std::runtime_error("saved spatial terrain disagrees with its generator");
    if (!density_preset_.empty() && (!typed_ || fingerprint == "none" || fingerprint != data_->fingerprint() ||
                                     (!independent_spawn_ && spawn_ != BlockPos{0, config_.floor_y, 0})))
        throw std::runtime_error("density world requires its original preset, spawn and data packs");
    if (trees && (fingerprint == "none" || fingerprint != data_->fingerprint()))
        throw std::runtime_error("flat tree generation requires the original data packs");
    if (trees && (flat_tree_->attempts != attempts || flat_tree_->rarity != rarity ||
                  weighted_count != !flat_tree_->choices.empty() ||
                  flat_tree_->blob != blob || flat_tree_->in_square != scattered ||
                  flat_tree_->varies() != varied))
        throw std::runtime_error("invalid saved flat tree generator");
    if (trees || !density_preset_.empty()) {
        const auto top = trees ? tree_top(config_, *flat_tree_) : config_.floor_y;
        // A standalone tree heading already has a canonical v13 encoding.
        const bool detached = !surface || spawn_ != BlockPos{0, top, 0} ||
            (!trees && std::bit_cast<std::uint32_t>(spawn_angle_));
        if (independent_spawn_ != detached) throw std::runtime_error("inconsistent saved generator spawn");
    }
    if (fingerprint != data_->fingerprint()) {
        if (!config_.builtin_pack.empty() && launch_.packs.packs.empty())
            throw std::runtime_error("saved experiment requires the original data packs");
        if (!recovery.inputs.empty()) throw std::runtime_error("replaying the world log requires the original data packs");
        // An open window's choice is saved as a position in a list the
        // packs decide: a recipe or, for a loom, a pattern. A server that
        // stops closes its windows first.
        for (auto& player : recovery.checkpoint.state.players) {
            if (player.table_recipe >= 0 || player.cutter_recipe >= 0 || player.loom_pattern >= 0)
                throw std::runtime_error("a saved open window requires the original data packs");
            // Limited crafting uses positions too. The v15 journal keeps the
            // names, including those missing until a pack returns.
            if (!player.knowledge.empty()) {
                player.known_crafting.clear();
                if (data_->game) player.known_crafting = server::crafting_indices(*data_->game, player.knowledge);
            }
        }
    }
    const auto refuse = [&](std::string_view why) {
        throw RefusedCheckpoint(std::format("the checkpoint at tick {} is refused: {}", recovery.checkpoint.state.time, why));
    };
    try {
        check_items(server::Wire(bundle_.protocol, data_->components), recovery, data_->game.get(), interrupt_);
    } catch (const std::runtime_error& e) {
        refuse(e.what());
    }
    // Numbers of pack entries mean nothing without the file that names them.
    const auto paintings = [&](auto&& visit) {
        for (auto& level : recovery.checkpoint.state.levels)
            for (auto& e : level.entities)
                if (e.kind == gameplay::EntityKind::painting) visit(e);
    };
    if (directory_ && !server::has_numbered(fs_, config_.world) && !server::numbered_entries(bundle_, *data_).empty()) {
        const auto own = server::game_components(bundle_, *data_);
        std::string found;
        paintings([&](const auto& e) { if (!own.painting_name(e.wall().object.painting())) found = "a painting"; });
        try {
            check_items(server::Wire(bundle_.protocol, own), recovery, data_->game.get(), interrupt_);
        } catch (const std::runtime_error& e) {
            found = e.what();
        }
        if (!found.empty())
            throw std::runtime_error(std::format("registry-entries.txt is missing in the world directory, and the world uses what it "
                "numbers ({}). Restore the file from a backup. With an empty file in its place, entries of data packs are numbered "
                "anew and can turn into others", found));
    }
    // A painting follows its definition. Without one, it becomes the first
    // painting of the registry, as on the official servers.
    paintings([&](auto& e) {
        auto& d = e.wall().object;
        const auto& context = data_->components;
        if (!context.painting_name) return;
        const auto name = context.painting_name(d.painting());
        if (!name) refuse("it has a painting of a data pack that neither the configured packs nor registry-entries.txt name");
        const auto now = context.painting(*name);
        // A log is replayed on the state it was written for.
        if (now == d.painting() || !recovery.inputs.empty()) return;
        d.hang(now);
        e.position = d.center(true);
    });
    // A client using a minimal registry cannot switch layouts later.
    // Check even sleeping columns before accepting the first connection.
    for (const auto& level : recovery.checkpoint.state.levels) {
        for (const auto& column : level.chunks) {
            if (!column.biomes) continue;
            if (habitat) refuse("unexpected stored biome in a fixed plains habitat");
            stored_biomes_ = true;
            for (const auto& key : column.biomes.palette())
                if (!server::registry_index(data_->registries, "minecraft:worldgen/biome", key))
                    refuse("unknown biome in stored column: " + key);
        }
    }
    // Read-only conversion of a checkpoint does not fabricate missing
    // terrain. Live access and journal replay both need the bound program.
    if (!structures_.flat_sets.empty() && fingerprint != data_->fingerprint() &&
        (fingerprint != "none" || !config_.packs.packs.empty()))
        throw std::runtime_error("flat structures require their original data packs");
    if (play || !recovery.inputs.empty()) {
        select_structures(fingerprint);
        for (const auto& level : recovery.checkpoint.state.levels) {
            if (level.pending_structures.empty()) continue;
            const auto& program = programs_[static_cast<std::size_t>(level.dimension)];
            if (!program)
                throw std::runtime_error("unfinished columns require a matching generation program");
            // Ordinary tickets have no command preflight. Verify retained
            // work before accepting any input that could load its column.
            const auto complete = [&](ChunkPos pos) -> std::optional<gameplay::ColumnStructures> {
                const auto found = std::ranges::lower_bound(level.chunks, pos, {}, [](const auto& c) { return c.pos; });
                if (found != level.chunks.end() && found->pos == pos) return found->structures;
                return {};
            };
            std::size_t bytes{};
            for (const auto& [pos, stage] : level.pending_structures) bytes += stage.bytes().size();
            for (const auto& [pos, stage] : level.pending_structures) {
                if (program->proposal(pos, stage)) continue;
                gameplay::StructureWindow window;
                if (!window.prepare(bundle_, level.dimension, std::span{&pos, 1}, program.get(),
                                    level.pending_structures, bytes, complete))
                    throw std::runtime_error(std::format("cannot resume unfinished column {} {} at {}", pos.x, pos.z, stage.status()));
            }
        }
    }
    replay(recovery, play);
    // A version 4 checkpoint may precede its startup cleanup. A replayed
    // first tick consumes it just as an uninterrupted one does.
    if (lifecycle_ == runtime::ChunkLifecycle::live && engine_->time() != recovery.checkpoint.state.time) typed_ = true;
    // Admissions of an input set aside are not reused either.
    for (const auto& input : recovery.inputs) {
        if (input.commands.empty()) continue;
        const auto last = input.commands.back().admission;
        if (last >= INT64_MAX) throw std::overflow_error("admission exhausted");
        admission = std::max(admission, last + 1);
    }
    commands_ = CommandQueue(command_capacity, admission);
}

// The commands of the first live tick after a recovery. Connections do not
// survive it. Durable tickets stay, including those created after the last
// checkpoint and only present in the log.
std::vector<std::pair<CommandBody, DimensionId>> World::startup_commands(const gameplay::WorldDump& state) {
    std::vector<std::pair<CommandBody, DimensionId>> out;
    const auto enqueue = [&](CommandBody body, DimensionId level = overworld) { out.emplace_back(std::move(body), level); };
    for (const auto& t : state.tickets)
        if (!retained_on_startup(t, typed_)) enqueue(RemoveTicket{t.id}, t.dimension);
    for (const auto& level : state.levels)
        for (const auto& p : level.presences) enqueue(PlayerPresence{p.player, {}, false, false}, level.dimension);
    enqueue(LevelsStarted{});
    // Reapply the dedicated server configuration after recovery. A world
    // with no explicit override already uses the configured fallback.
    if (state.default_game_mode && *state.default_game_mode != config_.game_mode)
        enqueue(SetDefaultGameMode{config_.game_mode});
    if (state.host_rules != config_.host_rules) enqueue(SetHostRules{config_.host_rules});
    if (!config_.host_rules.hardcore && state.difficulty != config_.difficulty) enqueue(SetDifficulty{config_.difficulty});
    const bool force_modes = config_.command_blocks && config_.force_game_mode;
    if (state.command_blocks != config_.command_blocks || state.forced_modes != force_modes)
        enqueue(SetCommandBlocks{config_.command_blocks, force_modes});
    const auto home = state.world_spawn ? state.world_spawn->position : spawn_;
    if (const auto start = start_ticket(bundle_, home, gameplay::game_rule_value(bundle_, state.game_rules, "spawnChunkRadius")))
        enqueue(*start);
    return out;
}

// The live server logs each input before executing it. If the engine throws,
// the log ends with that input, and replaying it would stop every restart at
// the same point. Set aside such an input, but only on proof: it is the last
// record, it fails again in a fresh engine with the same error, and the state
// before it can still advance. A state that cannot advance without input
// loses the units that the engine names, one by one, until it can. All other
// failures are reported as they are: one in front of later records is a
// replay divergence, and exhausted memory or an operating system error says
// nothing about the world.
void World::replay(const storage::Recovery& recovery, bool play) {
    bool told = false;
    const auto start = [&](const gameplay::WorldDump& state) {
        namespace boats = gameplay::detail::boats;
        if (boats::valid_links(state)) return runtime::server_engine_factory()(bundle_, config_.seed, options(), &state);
        auto mended = state;
        const auto lines = boats::mend_links(mended);
        if (!std::exchange(told, true))
            for (const auto& line : lines) std::cerr << "The saved world was repaired: " << line << '\n';
        return runtime::server_engine_factory()(bundle_, config_.seed, options(), &mended);
    };
    struct Fault {
        std::string error;
        runtime::FaultUnit unit;
    };
    const auto attempt = [](runtime::Engine& engine, const std::vector<Command>& commands) -> std::optional<Fault> {
        try {
            engine.advance(commands);
            return std::nullopt;
        } catch (const std::bad_alloc&) {
            throw;
        } catch (const std::system_error&) {
            throw;
        } catch (const std::exception& e) {
            const auto* unit = engine.fault_unit();
            return Fault{e.what(), unit ? *unit : runtime::FaultUnit{}};
        }
    };
    const auto& inputs = recovery.inputs;
    try {
        engine_ = start(recovery.checkpoint.state);
    } catch (const std::invalid_argument& e) {
        throw RefusedCheckpoint(std::format("the checkpoint at tick {} is refused: {}", recovery.checkpoint.state.time, e.what()));
    }
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        const auto fault = attempt(*engine_, inputs[i].commands);
        if (!fault) {
            if (i + 1 == inputs.size()) replayed_saves_ = engine_->block_effects().structures;
            continue;
        }
        const auto tick = inputs[i].tick;
        const auto& commands = inputs[i].commands;
        if (i + 1 != inputs.size())
            throw std::runtime_error(std::format("replay fails at tick {}, but the log continues to tick {}: {}", tick,
                                                 inputs.back().tick, fault->error));
        // A failed engine is unusable. Return to the last good tick.
        engine_ = start(recovery.checkpoint.state);
        for (std::size_t j = 0; j < i; ++j) engine_->advance(inputs[j].commands);
        const auto good = engine_->dump();
        const auto again = attempt(*start(good), commands);
        if (!again || again->error != fault->error)
            throw std::runtime_error(std::format("replay of tick {} failed once, but not in the same way again: {}", tick, fault->error));

        auto state = good;
        std::string actions;
        // Takes out one unit, or explains the refusal. No file has changed.
        const auto repair = [&](const Fault& cause, std::string_view when) {
            const auto what = faults::describe(cause.unit, &state, bundle_);
            const auto refuse = [&](std::string_view why) {
                throw std::runtime_error(std::format("the world cannot advance past tick {} even {}: {}, in {}. Nothing was removed: {}",
                                                     state.time, when, cause.error, what, why));
            };
            constexpr unsigned most = 16;
            if (!config_.contain_faults) refuse("on-fault is set to stop");
            if (std::ranges::count(actions, '\n') >= most) refuse(std::format("{} units have failed already", most));
            const auto gone = faults::remove(state, cause.unit, bundle_);
            if (!gone) refuse(gone.error());
            actions += std::format("FAULT tick {}: {}: {}. Repair: {}.\n", tick, what, cause.error, *gone);
        };
        const auto startup = [&](const gameplay::WorldDump& at) {
            auto admission = commands.empty() ? 0 : commands.back().admission;
            std::vector<Command> batch;
            for (auto& [body, level] : startup_commands(at)) batch.push_back({++admission, std::move(body), level});
            return batch;
        };
        // A replayed first tick has done the cleanup of an old checkpoint.
        const auto cleaned = [&](std::uint64_t time) {
            if (lifecycle_ == runtime::ChunkLifecycle::live && time != recovery.checkpoint.state.time) typed_ = true;
        };
        cleaned(state.time);
        // An export needs no further tick and shows the last good one.
        if (play)
            while (const auto idle = attempt(*start(state), {})) {
                // The turns of players, spawning and random ticks need the
                // connections that every restart ends. Without them the
                // world may advance as it is.
                std::optional<Fault> cause = idle;
                if (!faults::stored(cause->unit)) cause = attempt(*start(state), startup(state));
                if (!cause) break;
                repair(*cause, "without input");
            }
        const bool repaired = !actions.empty();
        if (repaired) engine_ = start(state);

        // Clients may have seen the effect of earlier prefixes of this
        // tick. Close the tick with those alone if they can be executed.
        // After a repair the whole input may run as well.
        const auto part = [&](std::size_t count) {
            return std::vector<Command>(commands.begin(), commands.begin() + static_cast<std::ptrdiff_t>(count));
        };
        std::optional<std::size_t> closing;
        if (repaired && !attempt(*start(state), commands)) closing = commands.size();
        else {
            // One of them can hold the cause itself, and then so does every
            // later one. A long freeze commits thousands: bisect.
            auto next = recovery.prefixes.begin();
            for (auto end = recovery.prefixes.end(); next != end;) {
                const auto middle = next + (end - next) / 2;
                if (attempt(*start(state), part(*middle))) end = middle;
                else {
                    closing = *middle;
                    next = middle + 1;
                }
            }
        }
        if (closing) {
            engine_->advance(part(*closing));
            replayed_saves_ = engine_->block_effects().structures;
        }
        const auto kept = closing.value_or(0);
        // The next live tick runs these commands. If they failed there, each
        // restart would set aside another input and stop again.
        if (play && lifecycle_ == runtime::ChunkLifecycle::live) {
            state = engine_->dump();
            cleaned(state.time);
            const auto removed = actions.size();
            while (const auto cause = attempt(*start(state), startup(state))) repair(*cause, "after a restart");
            if (actions.size() != removed) engine_ = start(state);
        }
        rejected_ = Rejected{{std::string(bundle_.id), std::string(bundle_.rules->id), config_.seed, good, extras_},
                             inputs[i], engine_->time(),
                             std::format("The simulation cannot execute the last logged input, tick {}: {}, in {}\n{}"
                                         "Withdrawn: {} of its {} commands. The world continues from tick {}.\n",
                                         tick, fault->error, faults::describe(fault->unit, &good, bundle_), actions,
                                         commands.size() - kept, commands.size(), engine_->time())};
        std::cerr << actions << "world recovery: " << rejected_->reason;
    }
}

gameplay::WorldDump World::session_state() const {
    // A session can query tickets before the first tick runs the queued removals.
    auto state = read_engine().dump();
    std::erase_if(state.tickets, [this](const auto& t) { return !retained_on_startup(t, typed_); });
    return state;
}

void World::start() {
    if (!prepared_) throw std::logic_error("world not prepared for startup");
    if (structures_.generate && !programs_.front())
        throw std::runtime_error("structure placement rules required for live generation");
    // Do not create even a lock file in a fresh directory until the
    // requested data has loaded and the listener has bound successfully.
    if (creating_) {
        check_directory(config_.world, false);
        auto recovered = directory_->recover();
        if (!recovered) throw std::runtime_error(recovered.error());
        if (*recovered) throw std::runtime_error("world created during startup");
    }
    auto state = engine_->dump();
    const bool upgrade = lifecycle_ == runtime::ChunkLifecycle::legacy;
    // Generations that the log before them does not lead to, or that end the
    // single-file layout. The next save has to be able to rely on them.
    const bool again = upgrade || rejected_ || (directory_ && directory_->trusted_generation().starts_with("ckpt-"));
    // The state that was refused may come out of the replay again. The world
    // goes on: no save replaces the last good generation before one opens.
    if (fell_back_ && again) {
        try {
            (void)runtime::server_engine_factory()(bundle_, config_.seed, options(), &state);
        } catch (const std::invalid_argument& e) {
            throw std::runtime_error(std::format("the replayed world cannot be saved: {}. No file was changed", e.what()));
        }
    }
    if (upgrade) {
        lifecycle_ = runtime::ChunkLifecycle::live;
        engine_.reset(); // all of it is in the state
        engine_ = runtime::server_engine_factory()(bundle_, config_.seed, options(), &state);
    }
    for (const auto& t : state.tickets)
        if (retained_on_startup(t, typed_) && t.id >= ticket_) {
            if (t.id >= INT32_MAX) throw std::overflow_error("ticket numbers exhausted");
            ticket_ = t.id + 1;
        }
    for (auto& [body, level] : startup_commands(state))
        if (!commands_.admit(std::move(body), level)) throw std::runtime_error("cannot initialize server commands");
    spawn_chunk_radius_ = gameplay::game_rule_value(bundle_, state.game_rules, "spawnChunkRadius");
    start_column_ = chunk_of(state.world_spawn ? state.world_spawn->position : spawn_);
    state = {};
    // Only publish after validating every startup command and counter.
    // A second generation on upgrade leaves a live fallback for the first
    // WAL segment written with the new lifecycle.
    // Likewise after setting an input aside: no fallback may replay it.
    prepared_ = false;
    const auto handover = std::make_shared<Handover>();
    if (directory_ && data_) require(server::save_numbered(fs_, config_.world, server::numbered_entries(bundle_, *data_)));
    if (directory_ && data_ && (config_.packs.packs != launch_.packs.packs || !disabled_packs_.empty()))
        require(server::save_pack_list(fs_, config_.world, data_->fingerprint(), server::pack_names(config_.packs), disabled_packs_));
    if (directory_) {
        auto settings = launch_;
        settings.packs = config_.packs;
        directory_->check_generations(generation_check(settings, *data_, loaded_, generators(), handover));
    }
    keep_templates(std::exchange(replayed_saves_, {}));
    if (rejected_) {
        require(directory_->set_aside(rejected_->base, rejected_->input, rejected_->end, rejected_->reason));
        std::cerr << "world recovery: kept the input and the state before it as rejected-* in " << config_.world.string() << '\n';
        rejected_.reset();
    }
    if (again && directory_) {
        // Nothing ticks yet. The world that is read back replaces the one in
        // memory, so this takes no more memory than any other start.
        handover->wanted = true;
        save(ticket_);
        engine_.reset();
        const bool opens = directory_->settle_fallback();
        report_checks();
        if (!opens || !handover->engine)
            throw std::runtime_error("the changed world does not open again: " + (checked_ ? checked_->reason : "no check was possible"));
        engine_ = std::move(handover->engine);
        handover->wanted = false;
    }
    save(ticket_);
    if (directory_) writer_ = std::make_unique<storage::LiveWriter>(*directory_, config_.sync);
}

storage::LiveWriter::Snapshot World::snapshot() const {
    return [taken = runtime::packed_snapshot(*engine_), bundle = std::string(bundle_.id), rules = std::string(bundle_.rules->id),
            seed = config_.seed, extras = extras_]() mutable {
        return storage::Checkpoint{std::move(bundle), std::move(rules), seed, taken.state(), std::move(extras), std::move(taken.blocks)};
    };
}

void World::saved(storage::LiveWriter::Result result) {
    if (!result.warning.empty()) std::cerr << "Early column writes failed (" << result.warning << ")\n";
    if (!result.status)
        throw std::runtime_error(std::format("world save at tick {} failed: {}", saving_tick_, result.status.error()));
}

bool World::poll_save() {
    if (!writer_) return true;
    if (!writer_->busy()) {
        require(writer_->settle_log(false));
        return true;
    }
    auto result = writer_->poll();
    if (!result) return false;
    saved(std::move(*result));
    return true;
}

void World::finish_save() {
    if (!writer_ || !writer_->busy()) return;
    // A slow disk is no failure. Only a server that ends has a deadline, and
    // the serving loop holds it.
    for (;;) {
        std::cerr << "Waiting for world save at tick " << saving_tick_ << '\n';
        if (auto result = writer_->poll(std::chrono::seconds(60))) return saved(std::move(*result));
    }
}

void World::select_forced(ForcedSaves selection, std::span<const gameplay::Ticket> tickets) {
    for (auto level : level_order) {
        const auto index = std::to_underlying(level);
        if (!selection[index] || (level != overworld && bundle_.rules->id != portal_rules)) continue;
        auto& previous = saved_forced_[index];
        previous.clear();
        for (const auto& t : tickets)
            if (t.dimension == level && permanent_forced_chunk(t, typed_)) previous.push_back(t);
    }
}

void World::remember_forced(ForcedSaves selection) {
    // This selection belongs to the game clock. A busy writer can skip the
    // physical checkpoint without changing what a clean stop will retain.
    if (bundle_.data_version == 4189 && std::ranges::contains(selection, true))
        select_forced(selection, runtime::saved_tickets(*engine_));
}

void World::request_save(std::uint64_t next_ticket, ForcedSaves selection, bool switch_log) {
    if (!writer_ || stopped_ || prepared_ || has_open_tick()) throw std::logic_error("no completed tick to save");
    remember_forced(selection);
    if (!poll_save()) {
        std::cerr << "Skipping autosave at tick " << engine_->time() << " (still saving tick " << saving_tick_ << ")\n";
        return;
    }
    update_metadata(next_ticket);
    saving_tick_ = engine_->time();
    try {
        require(writer_->start(snapshot(), column_template(),
                                switch_log && commands_.size() ? std::optional(commands_.next_admission() - 1) : std::nullopt));
    } catch (const std::bad_alloc&) {
        throw std::runtime_error("world save failed: out of memory taking the snapshot");
    } catch (const std::system_error& error) {
        throw std::runtime_error(std::format("world save failed: cannot start its thread: {}", error.what()));
    }
    changed_columns_ = false;
}

// Packs that were put into the folder since the last run join the others, as
// on the official servers. The world goes on without one it cannot use.
void World::adopt_packs() {
    if (launch_.packs.folder.empty() || !data_ || !data_->packs) return;
    auto names = server::pack_names(config_.packs);
    auto found = server::pack_names(server::find_packs(bundle_, launch_.packs));
    std::erase_if(found, [&](const auto& name) { return std::ranges::contains(names, name) || std::ranges::contains(disabled_packs_, name); });
    if (found.empty()) return;
    const auto add = [&](std::span<const std::string> more) {
        auto wanted = names;
        wanted.insert(wanted.end(), more.begin(), more.end());
        auto result = prepare_reload(wanted, true).get()(ticket_, {});
        if (result) names = std::move(wanted);
        return result;
    };
    if (add(found)) return;
    for (const auto& name : found)
        if (const auto result = add({&name, 1}); !result)
            std::cerr << "The new data pack " << name << " stays disabled. " << result.error() << '\n';
}

std::future<World::ApplyPacks> World::prepare_reload(const server::PackList& selection, bool starting) {
    // Capture only immutable input. The worker never reads the live world,
    // the command queue or a client. Its result runs on the owner.
    return std::async(std::launch::async,
        [this, &bundle = bundle_, active = data_, keep = loaded_, settings = launch_, selection, starting,
         tags = generator_tags_, sources = generators()]() mutable -> ApplyPacks {
            const auto failed = [](std::string reason) -> ApplyPacks {
                return [reason = std::move(reason)](auto, const auto&) -> storage::Status { return std::unexpected(reason); };
            };
            if (bundle.rules->id != portal_rules)
                return failed("This world requires its original data packs.");
            auto packs = server::select_readable(bundle, settings.packs, selection);
            if (!packs) return failed(packs.error());
            settings.packs = std::move(*packs);
            settings.packs.numbered = server::numbered_entries(bundle, *active);
            auto result = server::reload_data(bundle, settings.packs, *active, tags, starting);
            if (!result) return failed(result.error());
            auto next = std::move(*result);
            // Identical inputs and no load functions need no new history.
            // Release the redundant compilation here, off the tick thread.
            const auto* load = next->packs->tag("function", "minecraft:load");
            if (keep && next->fingerprint() == active->fingerprint() && (!load || load->empty())) {
                next = keep;
            } else {
                auto changed = std::make_shared<Generators>(*sources);
                // The terrain and all its stages remain a single immutable
                // program. The live placement services borrow the new stack.
                changed->generator = server::world_generator(bundle, *next->packs, sources->terrain, sources->seed);
                changed->templates = server::template_host(bundle, &*next->packs, next->components, next->game);
                if (!sources->terrain && sources->programs.front()) {
                    // Compact flat structure rows also bind the whole stack
                    // fingerprint. Reissue their source with the new identity.
                    auto pass = server::flat_structure_program(bundle, sources->seed, *next->packs, sources->biome,
                        flat_surface(bundle, sources->layers) + 1, sources->structures.flat_sets, sources->layers, sources->revision);
                    if (!pass) return failed(pass.error());
                    changed->programs.front() = std::move(*pass);
                }
                sources = std::move(changed);
            }
            return [this, active, keep, starting, settings = std::move(settings), next = std::move(next),
                    sources = std::move(sources)](std::uint64_t ticket, const PreparePacks& prepare) mutable -> storage::Status {
                if (active != data_ || !next) return std::unexpected("The active packs changed during reload.");
                return install_packs(std::move(settings), std::move(next), std::move(sources), ticket, prepare, starting);
            };
        });
}

storage::Status World::reload(const server::PackList& selection, std::uint64_t next_ticket, const PreparePacks& prepare) {
    return prepare_reload(selection).get()(next_ticket, prepare);
}

storage::Status World::install_packs(Config settings, std::shared_ptr<const server::ServerData> next,
                                     std::shared_ptr<const Generators> shared, std::uint64_t next_ticket,
                                     const PreparePacks& prepare, bool starting) {
    if (starting) {
        if (prepared_ || writer_ || lifecycle_ != runtime::ChunkLifecycle::live)
            return std::unexpected("The saved world needs one start with its own data packs.");
    } else if (prepared_ || stopped_ || pending_commands() || deferred_ || lifecycle_ != runtime::ChunkLifecycle::live)
        return std::unexpected("Data packs can only change between completed ticks.");
    if (directory_ && !writer_ && !starting) return std::unexpected("World opened for reading.");
    // A check can start another check of a newer save. Drain both under
    // the old packs before changing the checker. Even an unchanged reload
    // must see a save or log failure before preparing a client reply.
    finish_check();
    try {
        // What is not chosen now waits for a player to enable it.
        auto disabled = server::pack_names(server::find_packs(bundle_, launch_.packs));
        std::erase_if(disabled, [chosen = server::pack_names(settings.packs)](const auto& name) { return std::ranges::contains(chosen, name); });
        if (launch_.packs.folder.empty() || starting) disabled = disabled_packs_;
        if (next == loaded_) {
            if (directory_ && !starting && disabled != disabled_packs_)
                if (auto ok = server::save_pack_list(fs_, config_.world, next->fingerprint(), server::pack_names(settings.packs), disabled); !ok)
                    return ok;
            disabled_packs_ = std::move(disabled);
            return prepare ? prepare(next) : storage::Status{};
        }
        // Validate against the tick that actually finished, even if other
        // columns or scheduled calls arrived during compilation.
        World candidate(Probe{}, settings, *next);
        candidate.shared_ = std::move(shared);
        storage::Recovery recovery;
        auto& image = recovery.checkpoint;
        image.seed = config_.seed;
        image.state = engine_->dump();
        if (auto ok = server::rebind_packs(image.state, *data_, *next); !ok) return ok;
        image.extras = extras_;
        image.extras[metadata] = encode(config_.floor_y, spawn_, commands_.next_admission(), next_ticket,
            next->fingerprint(), typed_, config_.flat_layers, config_.flat_biome, config_.builtin_pack, config_.void_preset,
            flat_tree_, spawn_angle_, density_preset_, terrain_, config_.passive_spawning.value_or(false), independent_spawn_,
            bonus_chest_, structures_, revision_);
        candidate.restore(recovery, true);
        if (prepare) if (auto ok = prepare(next); !ok) return ok;
        if (directory_ && !starting && (settings.packs.packs != launch_.packs.packs || !disabled.empty()))
            if (auto ok = server::save_pack_list(fs_, config_.world, next->fingerprint(), server::pack_names(settings.packs), disabled); !ok)
                return ok;
        disabled_packs_ = std::move(disabled);

        engine_ = std::move(candidate.engine_);
        programs_ = std::move(candidate.programs_);
        generator_ = std::move(candidate.generator_);
        template_host_ = std::move(candidate.template_host_);
        loaded_ = std::move(next);
        data_ = loaded_.get();
    } catch (const std::exception& e) {
        return std::unexpected(e.what());
    }
    // A pack change is a checkpoint boundary. Do not let an older fallback
    // replay new inputs against the old data, even for a change at tick zero.
    // As with save(), a storage error from publication is fatal to this owner.
    config_.packs = settings.packs;
    if (directory_ && !starting) {
        directory_->check_generations(generation_check(settings, *data_, loaded_, generators(), {}));
        save(next_ticket);
        if (!directory_->settle_fallback()) throw std::runtime_error("Cannot reopen the data pack checkpoint");
        report_checks();
        save(next_ticket);
    }
    return {};
}

void World::save_if_due(std::uint64_t next_ticket, ForcedSaves selection) {
    if (has_open_tick()) throw std::logic_error("cannot schedule a save during an open command phase");
    if (prepared_) throw std::logic_error("world awaiting startup");
    if (stopped_) throw std::logic_error("world already stopped");
    if (!writer_ || !engine_->time()) return;
    const auto interval = config_.autosave;
    const auto offset = engine_->time() % interval;
    if (!offset) return request_save(next_ticket, selection);

    // Give the writer up to 20 seconds at the normal tick rate. For short
    // intervals leave half the window for fresh changes to accumulate.
    const auto lead = std::min<std::uint32_t>(400, interval / 2);
    if (!changed_columns_ || offset != interval - lead) return;
    if (!poll_save()) {
        std::cerr << "Skipping early column writes (still saving tick " << saving_tick_ << ")\n";
        return;
    }
    try {
        const auto status = writer_->prepare(snapshot(), column_template());
        if (!status) std::cerr << "Skipping early column writes (" << status.error() << ")\n";
    } catch (const std::exception& error) {
        std::cerr << "Skipping early column writes (" << error.what() << ")\n";
    }
}

void World::update_metadata(std::uint64_t next_ticket) {
    extras_[metadata] = encode(config_.floor_y, spawn_, commands_.next_admission(), next_ticket,
                               data_->fingerprint(), typed_, config_.flat_layers, config_.flat_biome, config_.builtin_pack,
                               config_.void_preset, flat_tree_, spawn_angle_, density_preset_, terrain_,
                               config_.passive_spawning.value_or(false), independent_spawn_, bonus_chest_, structures_, revision_);
}

void World::save(std::uint64_t next_ticket, SavePoint point, ForcedSaves selection) {
    if (has_open_tick()) throw std::logic_error("cannot checkpoint during an open command phase");
    if (prepared_) throw std::logic_error("world awaiting startup");
    if (stopped_) throw std::logic_error("world already stopped");
    if (!directory_) {
        stopped_ = point == SavePoint::shutdown;
        return;
    }
    if (lifecycle_ != runtime::ChunkLifecycle::live) throw std::logic_error("cannot save a historical replay");
    finish_save();
    if (writer_ && point == SavePoint::checkpoint) {
        request_save(next_ticket, selection);
        return finish_save();
    }
    if (writer_) require(writer_->settle_log());
    update_metadata(next_ticket);
    auto state = engine_->dump();
    bool replaced = false;
    if (bundle_.data_version == 4189) {
        // WAL recovery needs the live tickets, even for a dimension whose
        // last operation was a duplicate. Restore its previous selection
        // only at clean shutdown, after the last tick has committed.
        auto& tickets = state.tickets;
        select_forced(selection, tickets);
        for (auto level : level_order) {
            if (level != overworld && bundle_.rules->id != portal_rules) continue;
            const auto index = std::to_underlying(level);
            const auto managed = [&](const gameplay::Ticket& t) {
                return t.dimension == level && permanent_forced_chunk(t, typed_);
            };
            auto& previous = saved_forced_[index];
            if (!selection[index] && point == SavePoint::shutdown &&
                !std::ranges::equal(tickets | std::views::filter(managed), previous)) {
                std::erase_if(tickets, managed);
                tickets.insert(tickets.end(), previous.begin(), previous.end());
                replaced = true;
            }
        }
        if (replaced) {
            std::ranges::sort(tickets, {}, &gameplay::Ticket::id);
            if (std::ranges::adjacent_find(tickets, {}, &gameplay::Ticket::id) != tickets.end())
                throw std::logic_error("duplicate ticket ID at shutdown");
        }
    }
    if (point == SavePoint::shutdown && bundle_.rules->id == contracts::portal_rules) {
        // Vanilla retains the cooldown but not an accepted crossing
        // between the two entity turns on a clean restart. A checkpoint
        // during play must still be able to complete that turn after a crash.
        std::vector<ChunkKey> projected;
        for (auto& level : state.levels) {
            for (auto& e : level.entities) {
                if (e.kind != gameplay::EntityKind::item || !e.item().portal.waiting()) continue;
                e.item().portal = {};
                projected.push_back({level.dimension, chunk_of(block_of(e.position))});
            }
        }
        if (!projected.empty()) {
            directory_->mark_projected(projected);
            replaced = true;
        }
    }
    // Keep the fallback generation consistent with a successful clean stop.
    const auto publish = [&](gameplay::WorldDump snapshot) {
        std::string warning;
        auto status = directory_->checkpoint_columns({std::string(bundle_.id), std::string(bundle_.rules->id), config_.seed,
                                                       std::move(snapshot), extras_}, &warning, column_template());
        if (!warning.empty()) std::cerr << "Early column writes failed (" << warning << ")\n";
        require(std::move(status));
    };
    if (replaced) {
        publish(state);
        // A stopping server no longer ticks, but it should end soon. Without
        // the proof the older fallback stays.
        if (!directory_->settle_fallback(std::chrono::seconds(10)))
            std::cerr << "world save: the last two saves differ in what only a clean stop decides, because the first was not proven.\n";
        report_checks();
    }
    publish(std::move(state));
    changed_columns_ = false;
    stopped_ = point == SavePoint::shutdown;
}

// A birth or removal in an earlier command group can change a reservation
// before the clock advances. A cached snapshot cannot answer a login check.
bool World::entity_occupied(protocol::Uuid uuid) const {
    return config_.entity_namespace && engine_->entity_occupied({uuid.high, uuid.low});
}

World::FrozenBatch World::frozen_batch() const {
    // Movement may precede a hand action or a player turn by several
    // inbox rounds. One unsupported command defers the entire remainder.
    bool use = false;
    std::set<PlayerKey> recipients;
    const bool supported = commands_.all_pending([&](std::uint64_t, const CommandBody& body, DimensionId level) {
        if (const auto* grant = contracts::get_if<KnowRecipes>(&body)) {
            // The ordinary path can create an inventory. Frozen unlocks
            // only extend an existing player's crafting knowledge.
            if (bundle_.rules->id != portal_rules || !valid_dimension(static_cast<std::uint8_t>(level)) ||
                !data_ || !runtime::frozen_recipe_grant(*grant, data_->game.get())) return false;
            if (recipients.insert(grant->player).second) {
                const auto inventory = read_engine().player(grant->player);
                if (!inventory || !inventory->avatar) return false;
            }
            use = true;
            return true;
        }
        const auto* action = contracts::get_if<PlayerUseAnimal>(&body);
        const auto* drop = contracts::get_if<DropItem>(&body);
        const bool flight = contracts::holds_alternative<PlayerGlide>(body) || contracts::holds_alternative<PlayerBoost>(body);
        const bool rod = contracts::holds_alternative<PlayerFishing>(body);
        const bool projectile = contracts::holds_alternative<PlayerCrossbow>(body) ||
            contracts::holds_alternative<PlayerTrident>(body) || contracts::holds_alternative<PlayerSpinTick>(body);
        const auto* block = contracts::get_if<PlayerUse>(&body);
        const auto* bucket = contracts::get_if<PlayerUseItem>(&body);
        const bool ignite = contracts::holds_alternative<PlayerIgniteCreeper>(body);
        // Summons and world operations share the normal entity publication boundary, with
        // or without stores. A frozen prefix cannot publish them early. What a
        // client says about its loading creates and moves nothing.
        if (const auto* receipt = contracts::get_if<StoredPlacement>(&body);
            receipt && (receipt->summon || !receipt->actors.empty() ||
                        (receipt->operation && !std::holds_alternative<contracts::ClientLoading>(*receipt->operation)))) return false;
        const bool placement = contracts::holds_alternative<StoredPlacement>(body);
        const bool reveal = contracts::holds_alternative<ResolveLoot>(body);
        const auto* statistic = contracts::get_if<PlayerStatistic>(&body);
        const bool death_screen = statistic && statistic->action == StatisticAction::death_screen;
        const bool sign_edit = contracts::holds_alternative<PlayerSignUpdate>(body);
        const bool program = contracts::holds_alternative<BindPlayerName>(body) ||
                             contracts::holds_alternative<ChangeBlockData>(body) ||
                             contracts::holds_alternative<EditCommandBlock>(body);
        // Placing a structure can create entities, like a summons. The rest of
        // these edits changes only the block and what is saved.
        const auto* desk = contracts::get_if<EditEditor>(&body);
        if (desk && (desk->action == editor::Action::load || desk->action == editor::Action::generate)) return false;
        const bool horn = contracts::holds_alternative<PlayerHorn>(body);
        const auto* click = contracts::get_if<ContainerClick>(&body);
        const auto* close = contracts::get_if<CloseContainer>(&body);
        const bool trading = contracts::holds_alternative<PlayerVisit>(body) || contracts::holds_alternative<PlayerMerchant>(body);
        const bool cart = contracts::holds_alternative<PlayerCart>(body) || contracts::holds_alternative<PlayerBoat>(body) ||
                          (block && block->cart_only) ||
                          (click && click->cart.value) || (close && close->cart.value);
        const bool modern = (cart || trading || horn || sign_edit || program || desk || placement || reveal || death_screen || projectile || flight || ignite || rod || contracts::holds_alternative<PlayerFrozenTick>(body) ||
                             (drop && drop->bundle_index >= 0) || (block && block->restricted()) ||
                             (bucket && bucket->fish_bucket)) &&
                            bundle_.rules->id == portal_rules && valid_player_extension(body, level);
        const bool hand = (action && action->inspect_hand) || modern;
        const bool global = bundle_.rules->id == portal_rules &&
            (contracts::holds_alternative<ScoreMutation>(body) || contracts::holds_alternative<BossMutation>(body) ||
             contracts::holds_alternative<CommandStorage>(body) || contracts::holds_alternative<WorldBorderChange>(body));
        use |= hand || global;
        const bool input = contracts::holds_alternative<PlayerMove>(body) ||
                           contracts::holds_alternative<PlayerSneak>(body) || contracts::holds_alternative<PlayerResume>(body);
        if (level == overworld) return hand || global || input;
        return bundle_.rules->id == portal_rules && valid_dimension(static_cast<std::uint8_t>(level)) &&
               (input || (modern && (cart || trading || horn || sign_edit || program || desk || placement || reveal || death_screen || flight || ignite || rod || (block && block->block_only()) ||
                                     contracts::holds_alternative<PlayerFrozenTick>(body))));
    });
    if (!supported) return FrozenBatch::defer;
    return use ? FrozenBatch::apply : FrozenBatch::stage;
}

bool World::can_tick_frozen_players() const {
    return config_.player_rules && bundle_.rules->id == portal_rules && !prepared_ && !stopped_ && !deferred_ &&
           (!committed_ || baseline_) && pending_commands() < command_capacity / 2 &&
           // Their turns must not pile up behind activation_waits().
           !(writer_ && writer_->busy() && !writer_->framed()) &&
           frozen_batch() != FrozenBatch::defer;
}

// The first group of a world publishes a checkpoint with the new log format.
// It would have to sit out a running save on the simulation thread, so it
// stays in the queue instead.
bool World::activation_waits() {
    return writer_ && !writer_->framed() && !poll_save();
}

// That checkpoint writes every column that no save holds yet, which can take
// many seconds on a slow disk. If the clock runs, a save beside the ticks
// changes the log format instead, and the next tick executes the group. A
// stopped clock brings no tick: there an ordinary save takes the columns first,
// but only once.
bool World::saves_first(std::uint64_t next_ticket, bool running) {
    // A flat column costs far less than generated terrain.
    const std::size_t few = !terrain_ ? 128 : running ? 0 : 16;
    if (!writer_ || writer_->framed() || writer_->unsaved() <= few || (!running && saved_first_)) return false;
    saved_first_ = saved_first_ || !running;
    request_save(next_ticket, {}, running);
    return true;
}

std::optional<World::AppliedCommands> World::apply_frozen(std::uint64_t next_ticket) {
    if (prepared_ || stopped_) throw std::logic_error("world is not running");
    if (!config_.player_rules || deferred_ || !commands_.size() || (committed_ && !baseline_) || activation_waits()) return {};

    const auto batch = frozen_batch();
    if (batch == FrozenBatch::apply && saves_first(next_ticket, false)) return {};
    deferred_ = batch == FrozenBatch::defer;
    auto incoming = commands_.drain();
    if (staged_.empty()) staged_ = std::move(incoming);
    else staged_.insert(staged_.end(), std::make_move_iterator(incoming.begin()), std::make_move_iterator(incoming.end()));
    const auto pending = pending_commands();
    if (pending > command_capacity) throw std::length_error("frozen command capacity exceeded");
    commands_ = CommandQueue(command_capacity - pending, commands_.next_admission());
    if (batch != FrozenBatch::apply) return {};
    return apply_staged(next_ticket, true);
}

std::optional<World::AppliedCommands> World::apply_teleports(std::uint64_t next_ticket, bool operator_commands) {
    if (prepared_ || stopped_) throw std::logic_error("world is not running");
    if (!config_.player_rules || (!config_.allow_local_commands && !operator_commands) ||
        deferred_ || has_open_tick() || activation_waits() ||
        !staged_.empty() || !commands_.size() || commands_.size() > command_capacity / 2) return {};
    // Inspect in place. A group that has to wait must remain cancellable
    // and keep its original admissions and capacity.
    bool relocation = false;
    std::optional<DimensionId> world;
    const bool supported = commands_.all_pending([&](std::uint64_t, const CommandBody& body, DimensionId level) {
        if (!world) world = level;
        if (level != *world || !valid_dimension(static_cast<std::uint8_t>(level)) ||
            (level != overworld && bundle_.rules->id != portal_rules)) return false;
        if (const auto* player = contracts::get_if<PlayerPresence>(&body)) {
            relocation = true;
            return player->present && player->player != PlayerKey{} && player->held < 9;
        }
        if (const auto* add = contracts::get_if<AddTicket>(&body))
            return !add->lifetime && (add->type == TicketType::player_loading || add->type == TicketType::player_simulation);
        return contracts::holds_alternative<RemoveTicket>(body);
    });
    if (!supported || !relocation || saves_first(next_ticket, true)) return {};
    staged_ = commands_.drain();
    commands_ = CommandQueue(command_capacity - staged_.size(), commands_.next_admission());
    return apply_staged(next_ticket, false);
}

// Notes what the engine was running when it threw. The exception goes on as
// it is: this world object is of no further use.
template <class Run> auto World::execute(Run run) {
    try {
        return run();
    } catch (const std::exception& e) {
        const auto* unit = engine_->fault_unit();
        fault_ = std::format("tick {}: {}: {}", engine_->time() + 1,
                             unit ? faults::describe(*unit, nullptr, bundle_) : "work that is not known", e.what());
        throw;
    }
}

World::AppliedCommands World::apply_staged(std::uint64_t next_ticket, bool frozen) {

    if (directory_ && commands_.next_admission() > INT64_MAX) throw std::overflow_error("admission exhausted");
    if (engine_->time() == UINT64_MAX) throw std::overflow_error("time exhausted");
    TickInput input{engine_->time() + 1, std::exchange(staged_, {})};
    const bool activate = writer_ && !writer_->framed();
    storage::LiveWriter::Snapshot base;
    if (activate) {
        // Publish the old tick and first group together. Until this
        // point an ordinary world keeps its original log format.
        finish_save();
        update_metadata(next_ticket);
        saving_tick_ = engine_->time();
    }
    if (frozen && !baseline_) {
        auto state = engine_->dump();
        baseline_ = runtime::server_engine_factory()(bundle_, config_.seed, options(), &state);
        if (activate) {
            storage::Checkpoint c{std::string(bundle_.id), std::string(bundle_.rules->id), config_.seed, std::move(state), extras_};
            base = [c = std::move(c)]() mutable { return std::move(c); };
        }
    }
    if (activate) {
        saved(writer_->activate(base ? std::move(base) : snapshot(), input, column_template()));
        changed_columns_ = false;
    } else if (writer_) require(writer_->append(input, true, true));

    auto receipt = execute([&] { return engine_->apply_command_prefix(input.commands); });
    if (receipt.first_root != committed_ || receipt.target != input.tick)
        throw std::logic_error("command prefix order changed");
    committed_ += input.commands.size();
    return AppliedCommands{std::move(input.commands), std::move(receipt)};
}

contracts::editor::TemplateHandle World::template_file(std::string_view name) const {
    if (config_.world.empty()) return nullptr;
    auto found = server::find_template_file(bundle_, config_.world, name);
    if (found) return *found;
    std::cerr << "Structure " << name << " was not read (" << found.error() << ")\n";
    return nullptr;
}

// A structure block that a player saved writes a file, one that redstone
// saved does not. The world itself keeps both.
void World::keep_templates(const std::vector<runtime::SavedStructure>& saved) {
    if (config_.world.empty()) return;
    for (auto it = saved.begin(); it != saved.end(); ++it) {
        if (std::any_of(std::next(it), saved.end(), [&](const auto& later) { return later.name == it->name; })) continue;
        if (const auto ok = server::store_template_file(bundle_, config_.world, it->name, *it->value); !ok)
            std::cerr << "Structure " << it->name << " was not written (" << ok.error() << ")\n";
    }
}

void World::advance(std::vector<contracts::Command>* admitted) {
    if (prepared_) throw std::logic_error("world awaiting startup");
    if (stopped_) throw std::logic_error("cannot advance a stopped world");
    if (directory_ && !writer_) throw std::logic_error("world opened for reading");
    (void)poll_save();
    TickInput input{engine_->time() + 1, commands_.drain()};
    if (has_open_tick() || !staged_.empty())
        commands_ = CommandQueue(command_capacity, commands_.next_admission());
    if (!staged_.empty()) {
        staged_.insert(staged_.end(), std::make_move_iterator(input.commands.begin()),
                       std::make_move_iterator(input.commands.end()));
        input.commands = std::exchange(staged_, {});
    }
    // Tickets take effect together in the chunk stage. Keep every rule
    // command in admission order and append only the net ticket change
    // to this live tick. Replay uses the recorded commands verbatim.
    // An impulse runs after the ticket stage. Pick up the net change
    // from the last scheduled root before scanning this tick's admissions.
    auto radius = scheduled_radius_.value_or(spawn_chunk_radius_);
    auto home = shared_home_ ? shared_home_->position : spawn_;
    for (const auto& command : input.commands) {
        if (const auto* move = contracts::get_if<SetWorldSpawn>(&command.body);
            move && bundle_.rules->id == portal_rules && command.dimension == overworld && move->valid())
            home = move->position;
        const auto* rule = contracts::get_if<SetGameRule>(&command.body);
        if (rule && rule->name == "spawnChunkRadius" && valid_dimension(static_cast<std::uint8_t>(command.dimension)) &&
            gameplay::check_game_rule(bundle_, *rule))
            radius = rule->value;
    }
    if (radius != spawn_chunk_radius_ || (radius && chunk_of(home) != start_column_)) {
        const auto start = start_ticket(bundle_, home, radius);
        if (spawn_chunk_radius_ > 0 && !commands_.admit(RemoveTicket{spawn_ticket}))
            throw std::overflow_error("cannot remove the start ticket");
        if (start && !commands_.admit(*start))
            throw std::overflow_error("cannot add the start ticket");
        for (auto& extra : commands_.drain()) input.commands.push_back(std::move(extra));
    }
    if (directory_) {
        // Recovery must be able to store the next admission in signed metadata.
        if (commands_.next_admission() > INT64_MAX) throw std::overflow_error("admission exhausted");
        require(writer_->append(input, has_open_tick()));
    }
    if (admitted) *admitted = std::move(input.commands);
    execute([&] { engine_->advance(admitted ? *admitted : input.commands); });
    for (const auto& why : engine_->block_effects().refusals)
        std::cerr << std::format("tick {}: undid a command that left a state which cannot be saved: {}", engine_->time(), why) << '\n';
    keep_templates(engine_->block_effects().structures);
    baseline_.reset();
    committed_ = 0;
    deferred_ = false;
    spawn_chunk_radius_ = radius;
    start_column_ = chunk_of(home);
    shared_home_ = engine_->globals().world_spawn;
    scheduled_radius_.reset();
    // From command blocks, and from functions with or without those.
    for (const auto& setting : engine_->block_effects().rules)
        if (setting.name == "spawnChunkRadius") scheduled_radius_ = setting.value;
    typed_ = true;
    if (directory_) {
        const auto& columns = engine_->persistence().columns;
        writer_->mark_dirty(input.tick, columns);
        if (!columns.empty()) changed_columns_ = true;
        report_checks();
    }
}

void check_export_paths(const fs::path& world, const fs::path& requested) {
    if (world.empty()) throw std::invalid_argument("export requires --world");
    const auto target = server::anvil::export_destination(requested);
    disjoint(world, target);
    if (fs::exists(fs::symlink_status(target)) || fs::exists(fs::symlink_status(target.string() + ".partial")))
        throw std::invalid_argument("export destination or staging path already exists");
}

static std::optional<server::anvil::WorldgenSource> conversion_source(
    std::string_view preset, const Config& config, const VersionBundle& bundle, const server::ServerData& data,
    const std::vector<std::string>& sets, gameplay::ClimateTies ties = gameplay::ClimateTies::column) {
    if (!sets.empty() && !config.packs.packs.empty()) {
        if (!data.packs || !preset.empty() || config.flat_features || config.void_preset)
            throw std::invalid_argument("conversion requires the original flat structure pack");
        auto result = server::anvil::WorldgenSource::select_structures(bundle, config.packs, *data.packs,
                                                                       config.flat_layers, config.flat_biome, sets);
        if (!result) throw std::invalid_argument(result.error());
        return std::move(*result);
    }
    if (preset.empty() && !config.flat_features) return {};
    if (!data.packs) throw std::invalid_argument("conversion requires the original worldgen pack");
    if (config.flat_features && (config.flat_biome != "minecraft:plains" || config.flat_layers.empty() || config.void_preset))
        throw std::invalid_argument("tree conversion requires an explicit flat plains layer stack");
    auto result = config.flat_features
        ? server::anvil::WorldgenSource::select(bundle, config.packs, *data.packs, preset, config.flat_layers)
        : server::anvil::WorldgenSource::select(bundle, config.packs, *data.packs, preset, {}, ties);
    if (!result) throw std::invalid_argument(result.error());
    return std::move(*result);
}

server::anvil::ExportReport World::export_to(const std::filesystem::path& target,
                                             std::optional<contracts::PlayerKey> local_player) const {
    if (has_open_tick()) throw std::logic_error("cannot export an open command phase");
    if (config_.passive_spawning.value_or(false))
        throw std::runtime_error("Anvil cannot preserve the experimental passive spawning mode");
    if (!config_.builtin_pack.empty() && !config_.packs.packs.empty())
        throw std::runtime_error("Anvil conversion supports built-in packs without external ones");
    check_export_paths(config_.world, target);
    server::anvil::ExportOptions out;
    out.level_name = server::anvil::export_destination(config_.world).filename().string();
    out.seed = config_.seed;
    out.floor_y = config_.floor_y;
    out.flat_biome = config_.flat_biome;
    const auto ties = biomes() ? biomes()->climate_ties() : gameplay::ClimateTies::declaration;
    const auto external = conversion_source(density_preset_, config_, bundle_, *data_, structures_.flat_sets, ties);
    if (!external) out.flat_layers = config_.flat_layers;
    out.void_preset = config_.void_preset;
    out.spawn = spawn_;
    out.spawn_angle = spawn_angle_;
    out.bonus_chest = bonus_chest_;
    out.structures = structures_;
    if (config_.builtin_pack.empty()) out.components = data_->components;
    out.expected_entity_namespace = config_.entity_namespace;
    out.write_dimensions = bundle_.rules->id == contracts::portal_rules;
    if (out.write_dimensions) {
        out.players = server::anvil::PlayerFiles{data_->recipe_book.get(), data_->game.get()};
        out.players->local_player = local_player;
    } else if (local_player) throw std::invalid_argument("a local player requires v15");
    auto state = engine_->dump();
    if (bundle_.rules->id == portal_rules && !state.default_game_mode) state.default_game_mode = config_.game_mode;
    bool omitted = false;
    for (const auto& t : state.tickets) {
        if (managed_forced_chunk(t, typed_)) out.forced_chunks.push_back(t.center);
        else if (out.write_dimensions && permanent_forced_chunk(t, typed_))
            out.other_forced.push_back({t.dimension, t.center});
        else if (retained_on_startup(t, typed_)) omitted = true;
    }
    // Several runtime IDs can represent the same /forceload mark.
    std::ranges::sort(out.forced_chunks);
    const auto duplicates = std::ranges::unique(out.forced_chunks);
    out.forced_chunks.erase(duplicates.begin(), duplicates.end());
    std::ranges::sort(out.other_forced);
    const auto others = std::ranges::unique(out.other_forced);
    out.other_forced.erase(others.begin(), others.end());
    auto report = !config_.builtin_pack.empty()
        ? server::anvil::export_experimental_world(state, bundle_, target, *data_, out, external ? &*external : nullptr)
        : external ? server::anvil::export_pack_world(state, bundle_, target, *external, out)
        : server::anvil::export_world(state, bundle_, target, out);
    if (!report) throw std::runtime_error(report.error());
    if (bundle_.rules->id == portal_rules)
        report->notes.emplace_back(state.spawn_monsters ?
            "Set spawn-monsters=true in the destination server.properties to enable natural monster spawning." :
            "Set spawn-monsters=false in the destination server.properties to disable natural monster spawning.");
    if (bundle_.rules->id == portal_rules)
        report->notes.emplace_back(state.spawn_water_ambient ?
            "Use spawn-water-ambient=true to restore this setting on a new Circuit import." :
            "Use spawn-water-ambient=false to restore this setting on a new Circuit import.");
    if (omitted) report->notes.emplace_back("portal or nonstandard forced tickets are not exported");
    return std::move(*report);
}

server::anvil::ImportReport import_from(const Config& config, const server::ServerData& data,
                                        const std::filesystem::path& source, bool substitute, bool activate_spawners,
                                        bool activate_mobs, std::optional<contracts::PlayerKey> local_player) {
    if (config.passive_spawning.value_or(false))
        throw std::invalid_argument("experimental-passive-spawning is only available for new native worlds");
    if (!config.builtin_pack.empty() && !config.packs.packs.empty())
        throw std::invalid_argument("Anvil conversion supports built-in packs without external ones");
    if (config.world.empty()) throw std::invalid_argument("import requires --world");
    const auto& bundle = config.bundle();
    const auto revision = bundle.rules->id == portal_rules ? config.newest_generator : server::GeneratorRevision::original;
    check_selection(config, bundle, data);
    disjoint(source, config.world);
    check_directory(config.world, true);
    server::anvil::ImportOptions in;
    in.read_flat_biome = true;
    in.read_empty_flat = true;
    in.read_void_platform = true;
    in.read_tick_targets = bundle.rules->id == contracts::portal_rules;
    in.read_passive_spawners = activate_spawners;
    in.read_mob_spawners = activate_mobs;
    in.read_dimensions = bundle.rules->id == contracts::portal_rules;
    in.read_structure_settings = in.read_dimensions;
    if (in.read_dimensions) {
        in.players = server::anvil::PlayerFiles{data.recipe_book.get(), data.game.get()};
        in.players->local_player = local_player;
    } else if (local_player) throw std::invalid_argument("a local player requires v15");
    if (config.builtin_pack.empty()) in.components = data.components;
    in.entity_namespace = config.entity_namespace;
    if (substitute) in.unsupported = server::anvil::Unsupported::substitute;
    const auto external = conversion_source(config.density_preset, config, bundle, data, config.structure_sets);
    auto imported = !config.builtin_pack.empty()
        ? server::anvil::import_experimental_world(source, bundle, data, in, external ? &*external : nullptr)
        : external ? server::anvil::import_pack_world(source, bundle, *external, in)
        : server::anvil::import_world(source, bundle, in);
    if (!imported) throw std::runtime_error(imported.error());
    if (config.generate_structures.value_or(imported->report.structures.generate) != imported->report.structures.generate ||
        (config.flat_type && (config.structure_sets != imported->report.structures.flat_sets ||
                              imported->report.structures.inherit_flat)))
        throw std::invalid_argument("configured structure sets conflict with the imported world");
    if (config.bonus_chest.value_or(imported->report.bonus_chest) != imported->report.bonus_chest)
        throw std::invalid_argument("bonus-chest conflicts with the imported world");
    runtime::EngineOptions options;
    options.data = data.game;
    options.store_number = server::storage_edit::assign;
    options.chunk_lifecycle = runtime::ChunkLifecycle::live;
    auto layers = imported->report.flat_layers;
    const auto& biome = imported->report.flat_biome;
    const auto empty = imported->report.void_preset;
    if (config.flat_type && (layers != config.flat_layers || biome != config.flat_biome || empty != config.void_preset))
        throw std::invalid_argument("configured generator conflicts with the imported world");
    if (external && (external->tree() || external->flat_structures())) {
        options.flat_tree = external->tree();
        options.flat_layers = layers;
        options.overworld_spawn = imported->report.spawn;
    } else if (external) {
        // Determine the source of future columns using the imported seed.
        // The blocks already present in Anvil always take precedence.
        auto profile = server::read_density_preset(bundle, *data.packs, config.density_preset);
        if (profile) {
            layers = std::move(*profile);
            options.flat_layers = layers;
        } else {
            // A foreign structure family can be preserved even when the
            // server cannot yet run its decoration stage. Never mark such
            // a generator as the source of a staged reconstruction.
            const bool request = imported->report.structures.generate && !imported->report.bonus_chest;
            auto terrain = server::read_spatial_preset(bundle, *data.packs, config.density_preset,
                imported->report.seed, true, gameplay::ClimateTies::column, request, revision);
            if (!terrain && request) {
                imported->report.notes.push_back("Preserved a generator without activating its structure stage. " +
                                                 terrain.error());
                terrain = server::read_spatial_preset(bundle, *data.packs, config.density_preset,
                                                     imported->report.seed, true, gameplay::ClimateTies::column,
                                                     false, revision);
            }
            if (!terrain) throw std::runtime_error(terrain.error());
            options.terrain = std::move(*terrain);
            bind_stages(options);
        }
        options.overworld_spawn = imported->report.spawn;
    } else if (config.flat_layers.empty() && biome == "minecraft:plains" &&
        (layers.size() == 1 || (layers.size() == 2 && layers.front().block == "minecraft:air"))
        && layers.back() == gameplay::FlatLayer{"minecraft:stone", 1}) {
        // Preserve the legacy representation of an optional air gap
        // followed by exactly one layer of stone.
        options.overworld_floor_y = flat_surface(bundle, layers);
        layers.clear();
    } else if (!layers.empty()) options.flat_layers = layers;
    else if (empty) options.void_start_platform = empty->start_platform;
    else options.overworld_floor_y = config.floor_y;
    if (config.explicit_floor && options.overworld_floor_y != config.floor_y)
        throw std::invalid_argument("floor-y conflicts with the imported generator");
    const auto surface = options.terrain ? spatial_surface(bundle, *options.terrain) : std::nullopt;
    const auto floor = options.terrain ? surface.value_or(bundle.world.min_y) :
        empty ? bundle.world.min_y + (empty->start_platform ? 3 : -1) :
        options.overworld_floor_y ? *options.overworld_floor_y : flat_surface(bundle, layers);
    bool independent = false;
    auto generator_spawn = imported->report.spawn;
    auto generator_angle = imported->report.spawn_angle;
    if (imported->state.world_spawn) {
        // Reconstruct a valid generator reference independently of the
        // command point reported in level.dat. Keep the report verbatim.
        const auto origin = empty && !empty->start_platform ? 8 : 0;
        generator_spawn = {origin, floor, origin};
        generator_angle = 0;
        if (options.flat_tree) {
            auto saved = config;
            saved.floor_y = floor;
            saved.seed = imported->report.seed;
            generator_spawn.y = tree_top(saved, *options.flat_tree);
        }
        independent = options.terrain && !surface;
        options.overworld_spawn = generator_spawn;
    } else if (external && !external->flat_structures()) {
        options.overworld_spawn_angle = imported->report.spawn_angle;
        auto top = floor;
        if (options.flat_tree) {
            auto saved = config;
            saved.floor_y = floor;
            saved.seed = imported->report.seed;
            top = tree_top(saved, *options.flat_tree);
        }
        const bool angle = std::bit_cast<std::uint32_t>(imported->report.spawn_angle) != 0;
        independent = (options.terrain && !surface) || imported->report.spawn != BlockPos{0, top, 0} ||
                      (!options.flat_tree && angle);
        if (bundle.rules->id != portal_rules && (independent || angle))
            throw std::invalid_argument("custom preset requires its original spawn and heading");
    }
    // Give marks permanent IDs before validating the checkpoint. The first
    // live chunk phase reconciles their footprints against the sleeping columns.
    std::uint32_t next_ticket = 1000;
    for (const auto pos : imported->report.forced_chunks) {
        if (next_ticket == INT32_MAX) throw std::overflow_error("ticket numbers exhausted");
        imported->state.tickets.push_back({next_ticket++, pos, 0, TicketType::forced, 31, 0, overworld});
    }
    for (const auto& key : imported->report.other_forced) {
        if (next_ticket == INT32_MAX) throw std::overflow_error("ticket numbers exhausted");
        imported->state.tickets.push_back({next_ticket++, key.pos, 0, TicketType::forced, 31, 0, key.dimension});
    }
    // The Anvil directory contains no server.properties decision.
    // Use only the explicit launch setting for the new native history.
    imported->state.spawn_monsters = config.spawn_monsters.value_or(false);
    imported->state.spawn_water_ambient = config.spawn_water_ambient.value_or(false);
    if (bundle.rules->id == portal_rules)
        imported->report.notes.emplace_back(imported->state.spawn_monsters ?
            "Use spawn-monsters=true or omit it when reopening this world." :
            "Use spawn-monsters=false or omit it when reopening this world.");
    if (bundle.rules->id == portal_rules)
        imported->report.notes.emplace_back(imported->state.spawn_water_ambient ?
            "Use spawn-water-ambient=true or omit it when reopening this world." :
            "Use spawn-water-ambient=false or omit it when reopening this world.");
    runtime::server_engine_factory()(bundle, imported->report.seed, options, &imported->state);
    const auto radius = gameplay::game_rule_value(bundle, imported->state.game_rules, "spawnChunkRadius");
    (void)start_ticket(bundle, imported->report.spawn, radius);
    const bool generates = options.terrain || (external && external->flat_structures() &&
        imported->report.structures.generate && !imported->report.structures.flat_sets.empty());
    auto extra = encode(floor, generator_spawn, 1, next_ticket, data.fingerprint(), true, layers, biome,
                        config.builtin_pack, empty, options.flat_tree, generator_angle, config.density_preset,
                        options.terrain, false, independent, imported->report.bonus_chest,
                        imported->report.structures, generates ? revision : server::GeneratorRevision::original);
    std::optional<storage::FlatColumns> profile;
    // The first conversion checkpoint uses the same source as later saves.
    // External region files and edited biome palettes are never treated as
    // proof of a match. The column writer compares the complete payload.
    if (config.omit_pristine_columns)
        profile = storage::FlatColumns{options.overworld_floor_y, options.flat_layers, options.void_start_platform,
                                       options.flat_tree, options.terrain};
    if (profile && external && external->flat_structures() && data.packs &&
        imported->report.structures.generate && !imported->report.bonus_chest) {
        auto generated = server::flat_structure_program(bundle, imported->report.seed, *data.packs, biome,
            flat_surface(bundle, layers) + 1, imported->report.structures.flat_sets, layers,
            revision);
        // A round trip without subsequent play is valid for a pack we
        // can preserve exactly even if we cannot regenerate its columns.
        if (generated) profile->structures = std::move(*generated);
    }
    check_directory(config.world, true);
    storage::PosixFilesystem files;
    storage::WorldDirectory directory(files, config.world, std::string(bundle.id), std::string(bundle.rules->id), config.entity_namespace);
    require(directory.acquire());
    if (files.exists(config.world / "manifest")) throw std::invalid_argument("destination already holds a world");
    std::map<std::string, std::vector<std::byte>> extras{{metadata, std::move(extra)}};
    require(directory.checkpoint_columns({std::string(bundle.id), std::string(bundle.rules->id), imported->report.seed,
                                          std::move(imported->state), std::move(extras)},
                                         nullptr, std::move(profile)));
    if (!imported->report.losses.empty()) {
        // The world is complete without this list. It is for its operator.
        const auto file = config.world / "import-losses.txt";
        std::ofstream list(file, std::ios::binary);
        for (const auto& loss : imported->report.losses) list << server::anvil::loss_text(loss) << '\n';
        list.close();
        imported->report.notes.push_back(list ? "Each change and omission is listed with its place in " + file.string()
                                              : "Cannot write the list of changes to " + file.string());
    }
    return std::move(imported->report);
}
} // namespace circuit::app
