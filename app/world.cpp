// SPDX-License-Identifier: AGPL-3.0-only
#include "world.hpp"
#include "../src/server/anvil_experiment.hpp"
#include "../src/server/anvil_density.hpp"
#include "../src/server/biome_zoom.hpp"
#include "../src/server/flat_tree.hpp"
#include "../src/server/density_preset.hpp"
#include "../src/server/wire.hpp"
#include <circuit/runtime/strict.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <new>
#include <ranges>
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
        if (name == "manifest.tmp") continue;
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
std::vector<std::byte> encode(std::int32_t floor, BlockPos spawn, std::uint64_t admission, std::uint64_t ticket,
                              const std::string& fingerprint, bool typed, const gameplay::FlatLayers& layers,
                              std::string_view biome, std::string_view experiment,
                              std::optional<gameplay::VoidPreset> empty,
                              const std::optional<gameplay::FlatTree>& trees = {}, float angle = 0.f,
                              std::string_view preset = {}, const gameplay::Terrain::Handle& terrain = {},
                              bool habitat = false) {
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
    // Keep the spawning phase replayable even when no animal survives.
    if (habitat) {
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
        if (!server::density_preset_name(preset) || version != (spatial ? 4 : 5) || !typed || fingerprint == "none" ||
            spawn != BlockPos{0, floor, 0} || std::bit_cast<std::uint32_t>(angle))
            throw std::logic_error("inconsistent density preset");
        const auto field = terrain ? terrain->biomes() : nullptr;
        const bool local = field && field->climate_ties() == gameplay::ClimateTies::column;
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
    if (std::bit_cast<std::uint32_t>(angle)) w.varint(13).f32(angle);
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

void check_items(const server::Wire& wire, const storage::Recovery& recovery, const gameplay::GameData* game) {
    const auto check = [&](const ComponentPatch& patch) {
        if (patch.empty()) return;
        const auto components = wire.components().check(patch, wire.component_context());
        if (!components) throw std::runtime_error("saved item components: " + components.error());
        if (components->typed() != patch.typed()) throw std::runtime_error("saved item fields differ from components");
    };
    const auto& state = recovery.checkpoint.state;
    for (const auto& level : state.levels) {
        for (const auto& [_, be] : level.block_entities) {
            check(be.components);
            for (const auto& stack : be.slots) check(stack.components);
        }
        for (const auto& entity : level.entities) {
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
            const auto decoded = game->arrow_effects_of(shot.projectile);
            if (!decoded || (decoded->intangible && !shot.creative_only))
                throw std::runtime_error("invalid saved arrow components or pickup rights");
        }
    }
    for (const auto& player : state.players) {
        check(player.cursor.components);
        for (const auto& pearl : player.pearls) check(pearl.projectile.components);
        for (const auto& stack : player.slots) check(stack.components);
    }
    for (const auto& input : recovery.inputs)
        for (const auto& command : input.commands)
            std::visit([&](const auto& body) {
                if constexpr (requires { body.stack.components; }) check(body.stack.components);
            }, command.body);
}
void check_selection(const Config& config, const VersionBundle& bundle, const server::ServerData& data) {
    if (data.experiment() != config.builtin_pack || (data.packs && data.packs->builtin_experiment() != data.experiment()))
        throw std::invalid_argument("built-in pack and prepared data disagree");
    if (!config.builtin_pack.empty() &&
        (config.packs.vanilla_jar.empty() || !config.packs.packs.empty() || data.experiment_protocol() != bundle.protocol ||
         data.registry_packets().empty()))
        throw std::invalid_argument("built-in pack requires the matching verified configuration");
}
} // namespace

std::shared_ptr<const server::ServerData> load_world_data(const Config& config) {
    const auto& bundle = config.bundle();
    auto loaded = config.builtin_pack.empty() ? server::load_server_data(bundle, config.packs)
        : server::load_experimental_server_data(bundle, config.packs, config.builtin_pack);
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

static std::int32_t spatial_top(const VersionBundle& bundle, const gameplay::Terrain& terrain) {
    const auto cells = terrain.column({});
    for (int y = bundle.world.height - 1; y >= 0; --y) {
        if (cells[256 * y] == 0) continue;
        if (y + 2 >= bundle.world.height) break;
        return bundle.world.min_y + y;
    }
    throw std::invalid_argument("spatial terrain needs a solid surface and two free spawn cells");
}

// A compact spatial index must materialize its columns before ordinary
// checkpoint validation and journal replay. Resolve its source from the
// header, even if launch options no longer request compact saves.
std::expected<gameplay::Terrain::Handle, std::string> World::recover_terrain(const storage::Checkpoint& header) {
    const auto it = header.extras.find(metadata);
    if (it == header.extras.end() || header.bundle_id != bundle_.id || header.rules_id != bundle_.rules->id ||
        config_.flat_type || config_.explicit_floor || config_.packs.packs.empty() || !config_.builtin_pack.empty())
        return std::unexpected("spatial recovery needs the original world settings and data packs");
    protocol::Reader r(it->second);
    const auto version = r.varint();
    if (version != 15 && version != 16 && version != 22)
        return std::unexpected("missing spatial world settings");
    const auto name = r.string(256);
    if (!name || !server::density_preset_name(*name) ||
        (!config_.density_preset.empty() && config_.density_preset != *name) || r.varint() != 4)
        return std::unexpected("inconsistent spatial preset");
    // These are validated as part of the complete server record in restore().
    if (!r.i32() || !r.i32() || !r.i32() || !r.i32() || !r.i64() || !r.i32())
        return std::unexpected("truncated spatial world settings");
    const auto fingerprint = r.string(64);
    if (!fingerprint || *fingerprint == "none" || r.boolean() != true || r.remaining())
        return std::unexpected("invalid spatial world settings");
    if (!data_) {
        loaded_ = load_world_data(config_);
        data_ = loaded_.get();
    }
    check_selection(config_, bundle_, *data_);
    if (!data_->packs || *fingerprint != data_->fingerprint())
        return std::unexpected("spatial terrain requires its original data packs");
    const auto ties = version == 22 ? gameplay::ClimateTies::column : gameplay::ClimateTies::declaration;
    auto resolved = server::read_spatial_preset(bundle_, *data_->packs, *name, header.seed, version != 15, ties);
    if (resolved && ((version != 15) != static_cast<bool>((*resolved)->biomes()) ||
                     ((*resolved)->biomes() && (*resolved)->biomes()->climate_ties() != ties)))
        return std::unexpected("saved spatial biome source is missing");
    if (resolved) terrain_ = *resolved;
    return resolved;
}

void World::select_data(gameplay::ClimateTies ties) {
    if (!data_) {
        loaded_ = load_world_data(config_);
        data_ = loaded_.get();
    }
    check_selection(config_, bundle_, *data_);
    if (!density_preset_.empty()) {
        if (!data_->packs || config_.packs.packs.empty() || !config_.builtin_pack.empty())
            throw std::invalid_argument("a density preset requires its external pack");
        if (terrain_) {
            if (!terrain_->matches(bundle_, config_.seed) || !config_.flat_layers.empty())
                throw std::runtime_error("invalid recovered terrain source");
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
            auto terrain = server::read_spatial_preset(bundle_, *data_->packs, density_preset_, config_.seed, true, ties);
            if (!terrain) throw std::invalid_argument(layers.error() + " / " + terrain.error());
            terrain_ = std::move(*terrain);
        }
    }
    if (config_.flat_features) {
        if (!data_->packs || config_.packs.packs.empty() || !config_.builtin_pack.empty())
            throw std::invalid_argument("flat trees require the selected data pack");
        auto tree = server::read_flat_tree(*data_->packs, config_.flat_biome);
        if (!tree) throw std::invalid_argument(tree.error());
        flat_tree_ = std::move(*tree);
    }
}

runtime::EngineOptions World::options() const {
    runtime::EngineOptions result;
    result.data = data_->game;
    result.flat_tree = flat_tree_;
    result.native_plains_habitat = config_.passive_spawning.value_or(false);
    result.flat_biome = config_.flat_biome;
    // Older histories never use the saved spawn for item transfers.
    // They may still need a read-only export of an unplayable world.
    if (bundle_.rules->id == contracts::portal_rules) {
        result.overworld_spawn = spawn_;
        result.overworld_spawn_angle = spawn_angle_;
    }
    result.chunk_lifecycle = lifecycle_;
    if (terrain_) result.terrain = terrain_;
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
                                generator.void_start_platform, std::move(generator.flat_tree), std::move(generator.terrain)};
}

World::World(const Config& config, Open mode) : World(config, mode, nullptr) {}
World::World(const Config& config, const server::ServerData& data, Open mode) : World(config, mode, &data) {}

World::World(const Config& config, Open mode, const server::ServerData* data)
    : config_(config), bundle_(config_.bundle()), data_(data), spawn_{0, config_.floor_y, 0} {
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
        auto recovered = directory_->recover([this](const auto& header) { return recover_terrain(header); }, config_.sync);
        if (!recovered) throw std::runtime_error(recovered.error());
        if (!*recovered) throw std::runtime_error("saved world disappeared during startup");
        restore(**recovered);
    } else {
        creating_ = directory_ != nullptr;
        density_preset_.swap(config_.density_preset);
        select_data();
        if (terrain_) {
            config_.floor_y = spatial_top(bundle_, *terrain_);
            spawn_.y = config_.floor_y;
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
        for (const auto& [name, value] : config_.rules)
            gameplay::set_game_rule(bundle_, state.game_rules, {name, value});
        engine_ = runtime::server_engine_factory()(bundle_, config_.seed, options(), &state);
    }
    prepared_ = mode != Open::existing;
    if (mode == Open::play) start();
}

std::int64_t World::hashed_seed() const {
    // Recovery can select a different seed from the launch options.
    return server::hashed_world_seed(config_.seed);
}

void World::restore(storage::Recovery& recovery) {
    for (const auto& note : recovery.notes) std::cerr << "world recovery: " << note << '\n';
    config_.seed = recovery.checkpoint.seed;
    extras_ = std::move(recovery.checkpoint.extras);
    std::uint64_t admission = 1;
    std::string fingerprint = "none";
    std::string experiment;
    std::int32_t rarity{}, attempts{1};
    bool weighted_count = false;
    auto ties = gameplay::ClimateTies::declaration;
    bool trees = false, blob = false, varied = false, scattered = false, spatial = false, sampled_biomes = false;
    bool habitat = false;
    std::string biome = "minecraft:plains";
    gameplay::FlatLayers layers;
    std::optional<gameplay::VoidPreset> empty;
    lifecycle_ = runtime::ChunkLifecycle::legacy;
    if (const auto it = extras_.find(metadata); it != extras_.end()) {
        protocol::Reader r(it->second);
        auto v = r.varint();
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
            if (!preset || !server::density_preset_name(*preset) || !v || *v != (spatial ? 4 : 5))
                throw std::runtime_error("invalid saved density preset");
            density_preset_ = std::move(*preset);
        } else if (v && *v == 13) {
            const auto angle = r.f32();
            v = r.varint();
            if (!angle || !std::isfinite(*angle) || !std::bit_cast<std::uint32_t>(*angle) ||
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
            if (!saved || (*v == 7 && saved->empty()) || (trees && !saved->empty()) || !typed_)
                throw std::runtime_error("invalid saved experiment");
            experiment = std::move(*saved);
        }
        if (*v == 8 || *v == 9) {
            const auto structures = r.boolean();
            if (!structures) throw std::runtime_error("invalid empty world settings");
            empty = gameplay::VoidPreset{*structures, *v == 9};
        }
        if (r.remaining()) throw std::runtime_error("trailing server metadata");
        config_.floor_y = *floor;
        spawn_ = {*x, *y, *z};
        ticket_ = static_cast<std::uint32_t>(*ticket);
        admission = static_cast<std::uint64_t>(*counter);
        if (*v == 3 && bundle_.data_version == 4440 && admission == 1 && ticket_ == 1000 && recovery.inputs.empty())
            restore_import_clock(recovery.checkpoint.state);
    }
    if (config_.passive_spawning.value_or(habitat) != habitat)
        throw std::invalid_argument("experimental-passive-spawning conflicts with the saved world");
    config_.passive_spawning = habitat;
    // Select the generator before replay, including when the first access
    // to a new column exists only in the write-ahead log.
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
    if (!config_.builtin_pack.empty() && config_.builtin_pack != experiment)
        throw std::invalid_argument("built-in pack conflicts with the saved world");
    config_.builtin_pack = std::move(experiment);
    select_data(ties);
    if (spatial != static_cast<bool>(terrain_) || sampled_biomes != static_cast<bool>(biomes()) ||
        (biomes() && biomes()->climate_ties() != ties) ||
        (terrain_ && config_.floor_y != spatial_top(bundle_, *terrain_)))
        throw std::runtime_error("saved spatial terrain disagrees with its generator");
    if (!density_preset_.empty() && (!typed_ || fingerprint == "none" || fingerprint != data_->fingerprint() ||
                                     spawn_ != BlockPos{0, config_.floor_y, 0}))
        throw std::runtime_error("density world requires its original preset, spawn and data packs");
    if (trees && (fingerprint == "none" || fingerprint != data_->fingerprint()))
        throw std::runtime_error("flat tree generation requires the original data packs");
    if (trees && (flat_tree_->attempts != attempts || flat_tree_->rarity != rarity ||
                  weighted_count != !flat_tree_->choices.empty() ||
                  flat_tree_->blob != blob || flat_tree_->in_square != scattered ||
                  flat_tree_->varies() != varied || spawn_.x || spawn_.z ||
                  spawn_.y != tree_top(config_, *flat_tree_)))
        throw std::runtime_error("invalid saved flat tree spawn");
    if (fingerprint != data_->fingerprint()) {
        if (!config_.builtin_pack.empty()) throw std::runtime_error("saved experiment requires the original data packs");
        if (!recovery.inputs.empty()) throw std::runtime_error("replaying the world log requires the original data packs");
    }
    check_items(server::Wire(bundle_.protocol, data_->components), recovery, data_->game.get());
    // A client using a minimal registry cannot switch layouts later.
    // Check even sleeping columns before accepting the first connection.
    for (const auto& level : recovery.checkpoint.state.levels) {
        for (const auto& column : level.chunks) {
            if (!column.biomes) continue;
            if (habitat) throw std::runtime_error("unexpected stored biome in a fixed plains habitat");
            stored_biomes_ = true;
            for (const auto& key : column.biomes.palette())
                if (!server::registry_index(data_->registries, "minecraft:worldgen/biome", key))
                    throw std::runtime_error("unknown biome in stored column: " + key);
        }
    }
    replay(recovery);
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

// The live server logs each input before executing it. If the engine throws,
// the log ends with that input, and replaying it would stop every restart at
// the same point. Set aside such an input, but only on proof: it is the last
// record, it fails again in a fresh engine with the same error, and the state
// before it can still advance. Anything else is reported as it is: a failure
// in front of later records is a replay divergence, and exhausted memory or
// an operating system error says nothing about the input.
void World::replay(const storage::Recovery& recovery) {
    const auto start = [&](const gameplay::WorldDump& state) {
        return runtime::server_engine_factory()(bundle_, config_.seed, options(), &state);
    };
    const auto attempt = [](runtime::Engine& engine, const std::vector<Command>& commands) -> std::optional<std::string> {
        try {
            engine.advance(commands);
            return std::nullopt;
        } catch (const std::bad_alloc&) {
            throw;
        } catch (const std::system_error&) {
            throw;
        } catch (const std::exception& e) {
            return e.what();
        }
    };
    const auto& inputs = recovery.inputs;
    engine_ = start(recovery.checkpoint.state);
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        const auto fault = attempt(*engine_, inputs[i].commands);
        if (!fault) continue;
        const auto tick = inputs[i].tick;
        if (i + 1 != inputs.size())
            throw std::runtime_error(std::format("replay fails at tick {}, but the log continues to tick {}: {}", tick,
                                                 inputs.back().tick, *fault));
        // A failed engine is unusable. Return to the last good tick.
        engine_ = start(recovery.checkpoint.state);
        for (std::size_t j = 0; j < i; ++j) engine_->advance(inputs[j].commands);
        auto good = engine_->dump();
        const auto again = attempt(*start(good), inputs[i].commands);
        if (again != fault)
            throw std::runtime_error(std::format("replay of tick {} failed once, but not in the same way again: {}", tick, *fault));
        if (const auto idle = attempt(*start(good), {}))
            throw std::runtime_error(std::format("the world cannot advance past tick {} even without input: {}", tick - 1, *idle));
        // Clients may have seen the effect of earlier prefixes of this
        // tick. Close the tick with those alone if they can be executed.
        std::size_t kept = recovery.last_joined;
        const std::vector<Command> prefix(inputs[i].commands.begin(), inputs[i].commands.begin() + static_cast<std::ptrdiff_t>(kept));
        if (kept && attempt(*start(good), prefix)) kept = 0;
        if (kept) engine_->advance(prefix);
        rejected_ = Rejected{{std::string(bundle_.id), std::string(bundle_.rules->id), config_.seed, std::move(good), extras_},
                             inputs[i], engine_->time(),
                             std::format("The simulation cannot execute the last logged input, tick {}: {}\n"
                                         "Withdrawn: {} of its {} commands. The world continues from tick {}.\n",
                                         tick, *fault, inputs[i].commands.size() - kept, inputs[i].commands.size(), engine_->time())};
        std::cerr << "world recovery: " << rejected_->reason;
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
    // Do not create even a lock file in a fresh directory until the
    // requested data has loaded and the listener has bound successfully.
    if (creating_) {
        check_directory(config_.world, false);
        auto recovered = directory_->recover();
        if (!recovered) throw std::runtime_error(recovered.error());
        if (*recovered) throw std::runtime_error("world created during startup");
    }
    const auto state = engine_->dump();
    const bool upgrade = lifecycle_ == runtime::ChunkLifecycle::legacy;
    if (upgrade) {
        lifecycle_ = runtime::ChunkLifecycle::live;
        engine_ = runtime::server_engine_factory()(bundle_, config_.seed, options(), &state);
    }
    auto enqueue = [&](CommandBody body, DimensionId level = overworld) {
        if (!commands_.admit(std::move(body), level)) throw std::runtime_error("cannot initialize server commands");
    };
    // Connections do not survive recovery. Keep durable tickets, including
    // those created after the last checkpoint and only present in the log.
    for (const auto& t : state.tickets) {
        if (!retained_on_startup(t, typed_)) enqueue(RemoveTicket{t.id}, t.dimension);
        else if (t.id >= ticket_) {
            if (t.id >= INT32_MAX) throw std::overflow_error("ticket numbers exhausted");
            ticket_ = t.id + 1;
        }
    }
    for (const auto& level : state.levels)
        for (const auto& p : level.presences) enqueue(PlayerPresence{p.player, {}, false, false}, level.dimension);
    enqueue(LevelsStarted{});
    // Reapply the dedicated server configuration after recovery. A world
    // with no explicit override already uses the configured fallback.
    if (state.default_game_mode && *state.default_game_mode != config_.game_mode)
        enqueue(SetDefaultGameMode{config_.game_mode});
    if (state.difficulty != config_.difficulty) enqueue(SetDifficulty{config_.difficulty});
    spawn_chunk_radius_ = gameplay::game_rule_value(bundle_, state.game_rules, "spawnChunkRadius");
    if (const auto start = start_ticket(bundle_, spawn_, spawn_chunk_radius_)) enqueue(*start);
    // Only publish after validating every startup command and counter.
    // A second generation on upgrade leaves a live fallback for the first
    // WAL segment written with the new lifecycle.
    // Likewise after setting an input aside: no fallback may replay it.
    prepared_ = false;
    const bool again = upgrade || rejected_;
    if (rejected_) {
        require(directory_->set_aside(rejected_->base, rejected_->input, rejected_->end, rejected_->reason));
        std::cerr << "world recovery: kept the input and the state before it as rejected-* in " << config_.world.string() << '\n';
        rejected_.reset();
    }
    if (again) save(ticket_);
    save(ticket_);
}

void World::save_if_due(std::uint64_t next_ticket, ForcedSaves selection) {
    if (has_open_tick()) throw std::logic_error("cannot schedule a save during an open command phase");
    if (prepared_) throw std::logic_error("world awaiting startup");
    if (stopped_) throw std::logic_error("world already stopped");
    if (!directory_ || !engine_->time()) return;
    const auto interval = config_.autosave;
    const auto offset = engine_->time() % interval;
    if (!offset) return save(next_ticket, SavePoint::checkpoint, selection);

    // Give the writer up to 20 seconds at the normal tick rate. For short
    // intervals leave half the window for fresh changes to accumulate.
    const auto lead = std::min<std::uint32_t>(400, interval / 2);
    if (!changed_columns_ || offset != interval - lead) return;
    const auto status = directory_->prepare_columns(
        {std::string(bundle_.id), std::string(bundle_.rules->id), config_.seed, engine_->dump(), {}}, column_template());
    if (!status) std::cerr << "Skipping early column writes (" << status.error() << ")\n";
}

void World::update_metadata(std::uint64_t next_ticket) {
    extras_[metadata] = encode(config_.floor_y, spawn_, commands_.next_admission(), next_ticket,
                               data_->fingerprint(), typed_, config_.flat_layers, config_.flat_biome, config_.builtin_pack,
                               config_.void_preset, flat_tree_, spawn_angle_, density_preset_, terrain_,
                               config_.passive_spawning.value_or(false));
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
    update_metadata(next_ticket);
    auto state = engine_->dump();
    bool replaced = false;
    if (bundle_.data_version == 4189 && config_.allow_local_commands) {
        // WAL recovery needs the live tickets, even for a dimension whose
        // last operation was a duplicate. Restore its previous selection
        // only at clean shutdown, after the last tick has committed.
        auto& tickets = state.tickets;
        for (auto level : level_order) {
            if (level != overworld && bundle_.rules->id != portal_rules) continue;
            const auto index = std::to_underlying(level);
            const auto managed = [&](const gameplay::Ticket& t) {
                return t.dimension == level && permanent_forced_chunk(t, typed_);
            };
            auto& previous = saved_forced_[index];
            if (selection[index]) {
                previous.clear();
                for (const auto& t : tickets)
                    if (managed(t)) previous.push_back(t);
            } else if (point == SavePoint::shutdown &&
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
    if (replaced) publish(state);
    publish(std::move(state));
    changed_columns_ = false;
    stopped_ = point == SavePoint::shutdown;
}

// A birth or removal in an earlier command group can change a reservation
// before the clock advances. A cached snapshot cannot answer a login check.
bool World::entity_occupied(protocol::Uuid uuid) const {
    return config_.entity_namespace && engine_->entity_occupied({uuid.high, uuid.low});
}

std::optional<World::AppliedCommands> World::apply_frozen(std::uint64_t next_ticket) {
    if (prepared_ || stopped_) throw std::logic_error("world is not running");
    if (!config_.player_rules || deferred_ || !commands_.size() || (committed_ && !baseline_)) return {};

    // Only accept a whole group containing a hand or global action. Movement
    // and hand changes can precede it by several inbox turns. One unsupported
    // command defers the entire remainder to the next ordinary advance.
    auto incoming = commands_.drain();
    bool use = false;
    for (const auto& command : incoming) {
        const auto& body = command.body;
        const auto* action = std::get_if<PlayerUseAnimal>(&body);
        const bool hand = action && action->inspect_hand;
        const bool global = bundle_.rules->id == portal_rules &&
            (std::holds_alternative<ScoreMutation>(body) || std::holds_alternative<BossMutation>(body) ||
             std::holds_alternative<CommandStorage>(body));
        use |= hand || global;
        if (command.dimension != overworld ||
            !(hand || global || std::holds_alternative<PlayerMove>(body) || std::holds_alternative<PlayerSneak>(body) ||
              std::holds_alternative<PlayerResume>(body))) {
            deferred_ = true;
            break;
        }
    }
    if (staged_.empty()) staged_ = std::move(incoming);
    else staged_.insert(staged_.end(), std::make_move_iterator(incoming.begin()), std::make_move_iterator(incoming.end()));
    const auto pending = pending_commands();
    if (pending > command_capacity) throw std::length_error("frozen command capacity exceeded");
    commands_ = CommandQueue(command_capacity - pending, commands_.next_admission());
    if (deferred_ || !use) return {};
    return apply_staged(next_ticket, true);
}

std::optional<World::AppliedCommands> World::apply_teleports(std::uint64_t next_ticket) {
    if (prepared_ || stopped_) throw std::logic_error("world is not running");
    if (!config_.player_rules || !config_.allow_local_commands || deferred_ || has_open_tick() ||
        !staged_.empty() || !commands_.size() || commands_.size() > command_capacity / 2) return {};
    // Inspect in place. A group that has to wait must remain cancellable
    // and keep its original admissions and capacity.
    bool relocation = false;
    std::optional<DimensionId> world;
    const bool supported = commands_.all_pending([&](std::uint64_t, const CommandBody& body, DimensionId level) {
        if (!world) world = level;
        if (level != *world || !valid_dimension(static_cast<std::uint8_t>(level)) ||
            (level != overworld && bundle_.rules->id != portal_rules)) return false;
        if (const auto* player = std::get_if<PlayerPresence>(&body)) {
            relocation = true;
            return player->present && player->player != PlayerKey{} && player->held < 9;
        }
        if (const auto* add = std::get_if<AddTicket>(&body))
            return !add->lifetime && (add->type == TicketType::player_loading || add->type == TicketType::player_simulation);
        return std::holds_alternative<RemoveTicket>(body);
    });
    if (!supported || !relocation) return {};
    staged_ = commands_.drain();
    commands_ = CommandQueue(command_capacity - staged_.size(), commands_.next_admission());
    return apply_staged(next_ticket, false);
}

World::AppliedCommands World::apply_staged(std::uint64_t next_ticket, bool frozen) {

    if (directory_ && commands_.next_admission() > INT64_MAX) throw std::overflow_error("admission exhausted");
    if (engine_->time() == UINT64_MAX) throw std::overflow_error("time exhausted");
    TickInput input{engine_->time() + 1, std::exchange(staged_, {})};
    const bool activate = directory_ && !directory_->uses_prefix_wal();
    if ((frozen && !baseline_) || activate) {
        auto state = engine_->dump();
        if (frozen) baseline_ = runtime::server_engine_factory()(bundle_, config_.seed, options(), &state);
        if (activate) {
            // Publish the old tick and first group together. Until this
            // point an ordinary world keeps its original log format.
            update_metadata(next_ticket);
            std::string warning;
            require(directory_->checkpoint_with_prefix({std::string(bundle_.id), std::string(bundle_.rules->id), config_.seed,
                                                        std::move(state), extras_}, input, &warning, column_template()));
            if (!warning.empty()) std::cerr << "Early column writes failed (" << warning << ")\n";
            changed_columns_ = false;
        } else if (directory_) require(directory_->append_prefix(input));
    } else if (directory_) require(directory_->append_prefix(input));

    auto receipt = engine_->apply_command_prefix(input.commands);
    if (receipt.first_root != committed_ || receipt.target != input.tick)
        throw std::logic_error("command prefix order changed");
    committed_ += input.commands.size();
    return AppliedCommands{std::move(input.commands), std::move(receipt)};
}

void World::advance() {
    if (prepared_) throw std::logic_error("world awaiting startup");
    if (stopped_) throw std::logic_error("cannot advance a stopped world");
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
    auto radius = spawn_chunk_radius_;
    for (const auto& command : input.commands) {
        const auto* rule = std::get_if<SetGameRule>(&command.body);
        if (rule && rule->name == "spawnChunkRadius" && valid_dimension(static_cast<std::uint8_t>(command.dimension)) &&
            gameplay::check_game_rule(bundle_, *rule))
            radius = rule->value;
    }
    if (radius != spawn_chunk_radius_) {
        const auto start = start_ticket(bundle_, spawn_, radius);
        if (spawn_chunk_radius_ > 0 && !commands_.admit(RemoveTicket{spawn_ticket}))
            throw std::overflow_error("cannot remove the start ticket");
        if (start && !commands_.admit(*start))
            throw std::overflow_error("cannot add the start ticket");
        for (auto& extra : commands_.drain()) input.commands.push_back(std::move(extra));
    }
    if (directory_) {
        // Recovery must be able to store the next admission in signed metadata.
        if (commands_.next_admission() > INT64_MAX) throw std::overflow_error("admission exhausted");
        require(directory_->append(input, has_open_tick() || input.tick % config_.sync == 0));
    }
    engine_->advance(input.commands);
    baseline_.reset();
    committed_ = 0;
    deferred_ = false;
    spawn_chunk_radius_ = radius;
    typed_ = true;
    if (directory_) {
        const auto& columns = engine_->persistence().columns;
        directory_->mark_dirty(input.tick, columns);
        if (!columns.empty()) changed_columns_ = true;
    }
}

void check_export_paths(const fs::path& world, const fs::path& target) {
    if (world.empty()) throw std::invalid_argument("export requires --world");
    disjoint(world, target);
    if (fs::exists(fs::symlink_status(target)) || fs::exists(fs::symlink_status(target.string() + ".partial")))
        throw std::invalid_argument("export destination or staging path already exists");
}

static std::optional<server::anvil::WorldgenSource> conversion_source(
    std::string_view preset, const Config& config, const VersionBundle& bundle, const server::ServerData& data,
    gameplay::ClimateTies ties = gameplay::ClimateTies::column) {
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

server::anvil::ExportReport World::export_to(const std::filesystem::path& target) const {
    if (has_open_tick()) throw std::logic_error("cannot export an open command phase");
    if (config_.passive_spawning.value_or(false))
        throw std::runtime_error("Anvil cannot preserve the experimental passive spawning mode");
    check_export_paths(config_.world, target);
    server::anvil::ExportOptions out;
    out.level_name = config_.world.filename().string();
    out.seed = config_.seed;
    out.floor_y = config_.floor_y;
    out.flat_biome = config_.flat_biome;
    const auto ties = biomes() ? biomes()->climate_ties() : gameplay::ClimateTies::declaration;
    const auto external = conversion_source(density_preset_, config_, bundle_, *data_, ties);
    if (!external) out.flat_layers = config_.flat_layers;
    out.void_preset = config_.void_preset;
    out.spawn = spawn_;
    out.spawn_angle = spawn_angle_;
    if (config_.builtin_pack.empty()) out.components = data_->components;
    out.expected_entity_namespace = config_.entity_namespace;
    out.write_dimensions = bundle_.rules->id == contracts::portal_rules;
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
    auto report = external ? server::anvil::export_pack_world(state, bundle_, target, *external, out)
        : config_.builtin_pack.empty() ? server::anvil::export_world(state, bundle_, target, out)
        : server::anvil::export_experimental_world(state, bundle_, target, *data_, out);
    if (!report) throw std::runtime_error(report.error());
    if (omitted) report->notes.emplace_back("portal or nonstandard forced tickets are not exported");
    return std::move(*report);
}

server::anvil::ImportReport import_from(const Config& config, const server::ServerData& data,
                                        const std::filesystem::path& source, bool substitute, bool activate_spawners) {
    if (config.passive_spawning.value_or(false))
        throw std::invalid_argument("experimental-passive-spawning is only available for new native worlds");
    if (config.world.empty()) throw std::invalid_argument("import requires --world");
    const auto& bundle = config.bundle();
    check_selection(config, bundle, data);
    disjoint(source, config.world);
    check_directory(config.world, true);
    server::anvil::ImportOptions in;
    in.read_flat_biome = true;
    in.read_empty_flat = true;
    in.read_void_platform = true;
    in.read_tick_targets = bundle.rules->id == contracts::portal_rules;
    in.read_passive_spawners = activate_spawners;
    in.read_dimensions = bundle.rules->id == contracts::portal_rules;
    if (config.builtin_pack.empty()) in.components = data.components;
    in.entity_namespace = config.entity_namespace;
    if (substitute) in.unsupported = server::anvil::Unsupported::substitute;
    const auto external = conversion_source(config.density_preset, config, bundle, data);
    auto imported = external ? server::anvil::import_pack_world(source, bundle, *external, in)
        : config.builtin_pack.empty() ? server::anvil::import_world(source, bundle, in)
        : server::anvil::import_experimental_world(source, bundle, data, in);
    if (!imported) throw std::runtime_error(imported.error());
    runtime::EngineOptions options;
    options.data = data.game;
    options.chunk_lifecycle = runtime::ChunkLifecycle::live;
    auto layers = imported->report.flat_layers;
    const auto& biome = imported->report.flat_biome;
    const auto empty = imported->report.void_preset;
    if (config.flat_type && (layers != config.flat_layers || biome != config.flat_biome || empty != config.void_preset))
        throw std::invalid_argument("configured generator conflicts with the imported world");
    if (external && external->tree()) {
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
            auto terrain = server::read_spatial_preset(bundle, *data.packs, config.density_preset, imported->report.seed, true);
            if (!terrain) throw std::runtime_error(terrain.error());
            options.terrain = std::move(*terrain);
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
    const auto floor = options.terrain ? spatial_top(bundle, *options.terrain) :
        empty ? bundle.world.min_y + (empty->start_platform ? 3 : -1) :
        options.overworld_floor_y ? *options.overworld_floor_y : flat_surface(bundle, layers);
    if (external) {
        auto top = floor;
        if (options.flat_tree) {
            auto saved = config;
            saved.floor_y = floor;
            saved.seed = imported->report.seed;
            top = tree_top(saved, *options.flat_tree);
        }
        if (imported->report.spawn != BlockPos{0, top, 0} ||
            std::bit_cast<std::uint32_t>(imported->report.spawn_angle))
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
    runtime::server_engine_factory()(bundle, imported->report.seed, options, &imported->state);
    const auto radius = gameplay::game_rule_value(bundle, imported->state.game_rules, "spawnChunkRadius");
    (void)start_ticket(bundle, imported->report.spawn, radius);
    auto extra = encode(floor, imported->report.spawn, 1, next_ticket, data.fingerprint(), true, layers, biome,
                        config.builtin_pack, empty, options.flat_tree, imported->report.spawn_angle, config.density_preset,
                        options.terrain);
    std::optional<storage::FlatColumns> profile;
    // The first conversion checkpoint uses the same source as later saves.
    // External region files and edited biome palettes are never treated as
    // proof of a match. The column writer compares the complete payload.
    if (config.omit_pristine_columns)
        profile = storage::FlatColumns{options.overworld_floor_y, options.flat_layers, options.void_start_platform,
                                       options.flat_tree, options.terrain};
    check_directory(config.world, true);
    storage::PosixFilesystem files;
    storage::WorldDirectory directory(files, config.world, std::string(bundle.id), std::string(bundle.rules->id), config.entity_namespace);
    require(directory.acquire());
    if (files.exists(config.world / "manifest")) throw std::invalid_argument("destination already holds a world");
    require(directory.checkpoint_columns({std::string(bundle.id), std::string(bundle.rules->id), imported->report.seed,
                                          std::move(imported->state), {{metadata, std::move(extra)}}},
                                         nullptr, std::move(profile)));
    return std::move(imported->report);
}
} // namespace circuit::app
