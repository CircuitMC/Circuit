// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_program.hpp"
#include "generation_guard.hpp"
#include "feature_trees.hpp"
#include "biome_zoom.hpp"
#include "density_json.hpp"
#include "tile_cache.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/generation_meter.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/protocol/codec.hpp>
#include <algorithm>
#include <mutex>

namespace circuit::server::features {
namespace {
constexpr std::size_t column_budget = 8 * 1024 * 1024;
// The undecorated columns cost most, and every stage goes back to them.
constexpr std::size_t base_budget = 32 * 1024 * 1024;
using namespace density_json;
namespace registry = gameplay::registry;
using Meter = gameplay::GenerationMeter::Scope;

Block converted(std::uint32_t raw) {
    if (auto type = gameplay::physics::modeled_state_of(raw)) return *type;
    return Block::registered(raw);
}

bool in_world(Chunk pos) {
    constexpr int edge = contracts::world_border / 16;
    return pos.x >= -edge && pos.x < edge && pos.z >= -edge && pos.z < edge;
}

bool soft(std::string_view name) {
    return name == "short_grass" || name == "tall_grass" || name == "fern" || name == "large_fern" ||
           name == "snow" || name == "vine" || name == "dead_bush" || name == "bush" ||
           name == "seagrass" || name == "tall_seagrass" || name == "fire" || name == "soul_fire" ||
           name == "glow_lichen" || name == "hanging_roots" || name == "leaf_litter" || name == "resin_clump" ||
           name == "short_dry_grass" || name == "tall_dry_grass";
}

} // namespace

void Names::insert(std::string_view name) {
    static const auto blocks = [] {
        std::multimap<std::string_view, std::uint32_t> result;
        for (std::uint32_t block = 0; block < registry::block_count(); ++block) result.emplace(registry::game_name(block), block);
        return result;
    }();
    names_.insert(name);
    const auto [first, last] = blocks.equal_range(name);
    for (auto it = first; it != last; ++it) {
        if (it->second >= blocks_.size()) blocks_.resize(it->second + 1);
        blocks_[it->second] = true;
    }
}

Slot Materials::add(Block block, bool generated) {
    const auto raw = gameplay::physics::registry_state_of(block);
    const auto key = raw ? registry::block_of(*raw) : std::nullopt;
    if (!key || (!generated && !registry::block_entity_type(*raw).empty()))
        unsupported("feature material requires an object");
    objects |= !registry::block_entity_type(*raw).empty();
    const auto it = std::ranges::find(states, block);
    if (it != states.end()) return static_cast<Slot>(it - states.begin());
    if (states.size() == Terrain::material_limit)
        unsupported("feature material or palette capacity");
    const auto name = registry::game_name(*key);
    const Slot id = static_cast<Slot>(states.size());
    const bool water = block.is(gameplay::BlockType::water) || gameplay::waterlogged_block(block) ||
                       name == "bubble_column" || name == "seagrass" || name == "tall_seagrass" ||
                       name == "kelp" || name == "kelp_plant";
    const bool solid = registry::motion_blocking(*raw) && name != "water" && name != "lava" &&
                       name != "bubble_column" && name != "seagrass" && name != "tall_seagrass" &&
                       name != "kelp" && name != "kelp_plant";
    slots.push_back({block, *raw, name, block.is_air(), water, gameplay::is_lava(block), solid,
                 name.ends_with("_leaves"), block.is_air() || soft(name) || name == "water" || name == "lava", *key});
    states.push_back(block);
    return id;
}

Slot Materials::add(std::string_view release, std::string_view name, std::span<const registry::Property> properties) {
    const auto key = registry::find_block(release, name);
    const auto raw = key ? registry::state_of(*key, properties) : std::nullopt;
    if (!raw) unsupported("unknown feature state");
    return add(converted(*raw));
}

Slot Materials::special(std::string_view release, std::string_view name, std::span<const registry::Property> properties) {
    const auto key = registry::find_block(release, name);
    const auto raw = key ? registry::state_of(*key, properties) : std::nullopt;
    if (!raw || registry::block_entity_type(*raw).empty()) unsupported("unavailable object material");
    return add(converted(*raw), true);
}

Slot Materials::add(std::string_view release, const Json& data) {
    const auto& name = text(data, "Name");
    std::vector<registry::Property> properties;
    const auto* props = data.find("Properties");
    if (data.members().size() != (props ? 2u : 1u)) unsupported("feature block state");
    if (props) {
        if (props->kind() != Kind::object || props->members().size() > 32) unsupported("feature properties");
        for (const auto& entry : props->members())
            properties.emplace_back(entry.first, text(*props, entry.first));
    }
    return add(release, name, properties);
}

Slot Materials::alter(Slot value, std::string_view key, std::string_view property) {
    const auto raw = slots[value].raw;
    auto props = registry::properties(raw);
    auto match = std::ranges::find(props, key, &registry::Property::first);
    if (match == props.end()) unsupported("missing generated property");
    match->second = property;
    const auto changed = registry::state_of(*registry::block_of(raw), props);
    if (!changed) unsupported("invalid generated property");
    return add(converted(*changed));
}

int Window::tile(Chunk pos) const {
    const int x = pos.x - source.x, z = pos.z - source.z;
    return x < -1 || x > 1 || z < -1 || z > 1 || !in_world(pos) ? -1 : (z + 1) * 3 + x + 1;
}

void Window::consume() {
    if (--remaining_ < 0) throw std::invalid_argument("decoration exceeded its per-source operation limit");
}

Window::Mark Window::begin() {
    remaining_ = allowance;
    Mark mark{{}, changes_.objects.size(), changes_.residents.size()};
    for (std::size_t i = 0; i < mark.changes.size(); ++i) mark.changes[i] = changes_[static_cast<int>(i)].size();
    return mark;
}

void Window::undo(const Mark& mark) {
    for (int i = 0; i < 9; ++i) {
        auto& changes = changes_[i];
        const auto kept = mark.changes[static_cast<std::size_t>(i)];
        if (changes.size() == kept) continue;
        changes.resize(kept);
        // The remaining changes hold every write since the ground.
        auto& tile = tiles_[static_cast<std::size_t>(i)];
        tile.ready.reset();
        for (const auto& change : changes) plane(tile, change.cell / 256)[change.cell % 256] = change.state;
    }
    changes_.objects.resize(mark.objects);
    changes_.residents.resize(mark.residents);
}

int Window::cell(Site site) const {
    return (site.y - plan.shape.min_y) * 256 + (site.z & 15) * 16 + (site.x & 15);
}

bool Window::inside(Site p) const {
    return plan.shape.contains_y(p.y) && tile(contracts::chunk_of(p)) >= 0;
}

Window::Window(const Program& program, Chunk center, Terrain::Cells initial)
    : plan(program), source(center) {
    if (initial.size() != static_cast<std::size_t>(plan.shape.height) * 256)
        throw std::invalid_argument("wrong number of flat structure cells");
    tiles_[4].ground = std::make_shared<const gameplay::PackedColumn>(initial, Terrain::FluidUpdates{});
}

Window::Tile& Window::column(Chunk pos, int index) {
    auto& tile = tiles_[static_cast<std::size_t>(index)];
    if (!tile.ground) {
        if (!plan.ground) throw std::logic_error("flat piece crossed its owner column");
        tile.ground = plan.ground->packed(pos);
    }
    if (!tile.cells) {
        tile.cells = std::make_unique_for_overwrite<Slot[]>(static_cast<std::size_t>(plan.shape.height) * 256);
        tile.top = tile.ground->top();
    }
    return tile;
}

// The cells of one level of a tile.
Slot* Window::plane(Tile& tile, int y) {
    const auto level = static_cast<std::size_t>(y);
    auto* cells = tile.cells.get() + level * 256;
    if (!tile.ready[level]) {
        tile.ground->copy_plane(level, cells);
        tile.ready.set(level);
    }
    return cells;
}

Slot& Window::slot(Site pos) {
    if (live_) {
        const std::array key{pos.x, pos.y, pos.z};
        const auto known = touched_.find(key);
        return known != touched_.end() ? known->second : touched_.emplace(key, live_(pos)).first->second;
    }
    const auto chunk = contracts::chunk_of(pos);
    auto& tile = column(chunk, this->tile(chunk));
    const int y = pos.y - plan.shape.min_y;
    tile.top = std::max(tile.top, y + 1);
    return plane(tile, y)[(pos.z & 15) * 16 + (pos.x & 15)];
}

Slot Window::get(Site pos) {
    if (!plan.shape.contains_y(pos.y)) return 0;
    const auto chunk = contracts::chunk_of(pos);
    const int i = tile(chunk);
    if (i < 0) return 0;
    if (live_) return slot(pos);
    auto& tile = column(chunk, i);
    const int y = pos.y - plan.shape.min_y;
    return y < tile.top ? plane(tile, y)[(pos.z & 15) * 16 + (pos.x & 15)] : Slot{0};
}

const Material& Window::at(Site pos) { return plan.materials[get(pos)]; }

bool Window::put(Site pos, Slot slot, std::uint16_t detail) {
    const auto chunk = contracts::chunk_of(pos);
    const int i = tile(chunk);
    if (i < 0 || !plan.shape.contains_y(pos.y)) return false;
    const int offset = cell(pos);
    auto& current = this->slot(pos);
    if (current == slot && !detail) return false;
    consume();
    current = slot;
    changes_[i].push_back({offset, slot, detail});
    if (growth) growth->emplace_back(pos, plan.materials[slot].block);
    return true;
}

bool Window::stamp(Site pos, Slot slot) {
    if (!inside(pos)) return false;
    const auto chunk = contracts::chunk_of(pos);
    const int i = tile(chunk);
    const int offset = cell(pos);
    consume();
    this->slot(pos) = slot;
    changes_[i].push_back({offset, slot, Change::structural});
    return true;
}

void Window::resident(gameplay::Entity actor) {
    if (!plan.residents || !contracts::within_border(actor.position) ||
        !plan.shape.contains_position_y(actor.position.y) || !inside(contracts::block_of(actor.position)))
        throw std::invalid_argument("feature entity outside decoration window");
    if (changes_.residents.size() >= 4096) throw std::invalid_argument("too many generated residents");
    consume();
    changes_.residents.emplace_back(std::make_shared<const gameplay::Entity>(std::move(actor)));
}

bool Window::install(Site pos, Slot slot, gameplay::BlockEntity value) {
    if (!inside(pos)) return false;
    if (changes_.objects.size() >= 4096) throw std::invalid_argument("too many generated objects");
    const auto& material = plan.materials[slot];
    if (!material.block.is(value.kind) || registry::block_entity_type(material.raw).empty())
        throw std::invalid_argument("wrong block for generated object");
    consume();
    const auto chunk = contracts::chunk_of(pos);
    const int index = tile(chunk);
    const int offset = cell(pos);
    this->slot(pos) = slot;
    changes_[index].push_back({offset, slot, static_cast<std::uint16_t>(2 + changes_.objects.size())});
    changes_.objects.emplace_back(std::make_shared<const gameplay::BlockEntity>(std::move(value)));
    if (growth) growth->emplace_back(pos, material.block, changes_.objects.back());
    return true;
}

int Window::top(Site pos, Surface surface) {
    const auto chunk = contracts::chunk_of(pos);
    const int i = tile(chunk);
    if (i < 0) return plan.shape.min_y;
    if (live_) {
        const bool floor = surface == Surface::ocean || surface == Surface::initial_ocean;
        const bool any = surface == Surface::world || surface == Surface::initial_world;
        for (int y = plan.shape.min_y + plan.shape.height; y > plan.shape.min_y; --y) {
            const auto& m = at({pos.x, y - 1, pos.z});
            if (!m.air && (any || (floor ? m.solid : (m.solid || m.fluid()) && (surface == Surface::motion || !m.leaves))))
                return y;
        }
        return plan.shape.min_y;
    }
    const bool initial = surface == Surface::initial_world || surface == Surface::initial_ocean;
    const int at = (pos.z & 15) * 16 + (pos.x & 15);
    if (surface == Surface::initial_world) surface = Surface::world;
    if (surface == Surface::initial_ocean) surface = Surface::ocean;
    if (!initial || !plan.ground) return this->surface(column(chunk, i), at, surface);
    auto& heights = tiles_[static_cast<std::size_t>(i)].heights;
    if (!heights) {
        const auto survey = [&] {
            return InitialHeights::survey(*(plan.initial ? plan.initial : plan.ground)->packed(chunk), plan.materials, plan.shape.min_y);
        };
        heights = plan.initial && plan.initial_heights ? plan.initial_heights->get(chunk, survey) : survey();
    }
    return (surface == Surface::ocean ? heights->ocean : heights->world)[static_cast<std::size_t>(at)];
}

InitialHeights::Saved InitialHeights::survey(const gameplay::PackedColumn& column, const Materials& materials, int min_y) {
    auto result = std::make_shared<Maps>();
    const auto fill = [&](auto& map, auto&& stops) {
        map.fill(static_cast<std::int16_t>(min_y));
        std::array<Slot, 256> cells;
        int missing = 256;
        for (int y = column.top(); y > 0 && missing; --y) {
            const auto level = static_cast<std::size_t>(y) - 1;
            if (column.uniform(level) && !stops(materials[column.at(level * 256)])) continue;
            column.copy_plane(level, cells.data());
            for (std::size_t i = 0; i < map.size(); ++i) {
                if (map[i] != min_y || !stops(materials[cells[i]])) continue;
                map[i] = static_cast<std::int16_t>(min_y + y);
                --missing;
            }
        }
    };
    fill(result->world, [](const Material& m) { return !m.air; });
    fill(result->ocean, [](const Material& m) { return !m.air && m.solid; });
    return result;
}

int Window::surface(Tile& tile, int column, Surface surface) {
    for (int y = tile.top; y > 0; --y) {
        const auto& m = plan.materials[plane(tile, y - 1)[column]];
        if (m.air) continue;
        if (surface == Surface::world ||
            (surface == Surface::ocean ? m.solid :
             (m.solid || m.fluid()) && (surface == Surface::motion || !m.leaves)))
            return plan.shape.min_y + y;
    }
    return plan.shape.min_y;
}

Slot Window::biome(Site pos) {
    if (live_biome_) return live_biome_(pos);
    if (!plan.biomes.field) return 0;
    const auto chunk = contracts::chunk_of(pos);
    const int index = tile(chunk);
    if (index < 0) return 0;
    auto& window = tiles_[index].biomes;
    if (window.empty()) window = plan.biomes.window(chunk);
    const int y = std::clamp(pos.y, plan.shape.min_y, plan.shape.min_y + plan.shape.height - 1);
    return block_biome(chunk, plan.shape, plan.hash, window, pos.x & 15, y, pos.z & 15);
}

bool Window::active(const Mask& mask) {
    if (!plan.biomes.field) return mask.test(0);
    if (mask.count() == plan.biomes.field->palette().size()) return true;
    for (int i = 0; i < 9; ++i) {
        const Chunk chunk{source.x + i % 3 - 1, source.z + i / 3 - 1};
        if (!in_world(chunk)) continue;
        auto& ids = tiles_[i].included;
        if (!ids) {
            ids.emplace();
            for (Slot id : plan.biomes.field->column(chunk)) ids->set(id);
        }
        if ((*ids & mask).any()) return true;
    }
    return false;
}

Json Compiler::resource(std::string_view type, const std::string& name) const {
    const auto* files = packs.resources(type);
    if (!files || !protocol::valid_identifier(name) || name.size() > 256) unsupported(type);
    const auto found = files->find(name);
    if (found == files->end() || found->second.size() > 256 * 1024) unsupported(name);
    const auto parsed = Json::parse(found->second);
    if (!parsed || parsed->kind() != Kind::object) unsupported(name);
    return *parsed;
}

namespace {
// Cache complete proposals by source. The key never depends on which
// target first asked for them. Shared ownership survives eviction, and
// a miss does not hold the lock while reading another generation stage.
class Pass {
    // Wide enough for the rim of a view of 32 columns on each side: a
    // proposal that has to be made again makes the stages below it again.
    // The pool holds what the official packs write for all slots of a pass;
    // the ores are by far the largest with some 100 KiB per column.
    Program plan_;
    std::shared_ptr<CachePool> pool_;
    WeighedCache<const Edits, 32> cache_{*pool_, std::size_t{8} << 20};
    std::vector<StateMask> guards_;
    SkipLog log_;

    static std::size_t weight(const Edits& edits) {
        std::size_t bytes = sizeof(Edits);
        for (const auto& tile : edits.tiles) bytes += tile.capacity() * sizeof(Change);
        // The control block and the lists of an object or a body are estimated.
        return bytes + edits.objects.size() * (sizeof(gameplay::BlockEntity) + 256) +
               edits.residents.size() * (sizeof(gameplay::Entity) + 256);
    }

    std::shared_ptr<const Edits> proposals(Chunk src) const {
        if (auto kept = cache_.find(src)) return kept;
        const Meter scope("proposals", this, src);
        Window window(plan_, src);
        for (const auto& entry : plan_.placements) {
            if (!window.active(entry.active)) continue;
            Stream rng{gameplay::decoration::stream(plan_.seed, plan_.factors, src.x, src.z, entry.step, entry.index)};
            const Meter inner(entry.name.empty() ? "a structure pass" : std::string_view(entry.name), nullptr, src);
            const auto mark = window.begin();
            try {
                entry.action(window, contracts::chunk_origin(src, plan_.shape.min_y), rng);
            } catch (const std::invalid_argument& e) {
                // One feature of a pack asks for more than a column may cost.
                log_(entry.name.empty() ? "a structure pass" : entry.name.starts_with("structure ") ? entry.name : "feature " + entry.name, src, e.what());
                window.undo(mark);
            }
        }
        auto edits = window.finish();
        for (auto& tile : edits.tiles) tile.shrink_to_fit();
        const auto result = std::make_shared<const Edits>(std::move(edits));
        cache_.keep(src, result, weight(*result));
        return result;
    }
public:
    explicit Pass(Program plan) : plan_(std::move(plan)), pool_(plan_.ground->pool() ? plan_.ground->pool() : proposal_pool()) {
        for (const auto& accepts : plan_.guards) {
            auto& mask = guards_.emplace_back();
            for (std::size_t slot = 0; slot < plan_.materials.slots.size(); ++slot)
                if (accepts(plan_.materials, static_cast<Slot>(slot))) mask.set(slot);
        }
        plan_.guards.clear();
    }
    void turns(Chunk dest, Terrain::FluidUpdates& out) const {
        const auto base = contracts::chunk_origin(dest, plan_.shape.min_y);
        for (int i = 0; i < 9; ++i) {
            const Chunk source{dest.x + i % 3 - 1, dest.z + i / 3 - 1};
            if (!in_world(source)) continue;
            const auto edits = proposals(source);
            for (const auto& change : (*edits)[8 - i]) {
                const bool of_block = change.detail == Change::turn, now = change.detail == Change::spring;
                if (change.detail != 1 && !of_block && !now) continue;
                const auto n = change.cell;
                const Site site{base.x + n % 16, base.y + n / 256, base.z + n / 16 % 16};
                auto& update = out.emplace_back(site, plan_.materials[change.state].block);
                if (now || of_block) update.delay = 0;
                update.block = of_block;
            }
        }
    }
    void residents(Chunk dest, std::vector<gameplay::Entity>& out, std::int64_t day_time) const {
        for (int i = 0; i < 9; ++i) {
            const Chunk source{dest.x + i % 3 - 1, dest.z + i / 3 - 1};
            if (!in_world(source)) continue;
            const auto edits = proposals(source);
            for (const auto& body : edits->residents) {
                if (contracts::chunk_of(contracts::block_of(body->position)) != dest) continue;
                auto& actor = out.emplace_back(*body);
                if (plan_.at_birth) plan_.at_birth(actor, day_time);
            }
        }
    }
    void objects(Chunk dest, Terrain::BlockEntities& out) const {
        const auto base = contracts::chunk_origin(dest, plan_.shape.min_y);
        // Whether a guarded write counts depends on the cell it finds.
        std::array<std::shared_ptr<const Edits>, 9> sources;
        bool any = !out.empty(), guarded = false;
        for (int i = 0; i < 9; ++i) {
            const Chunk source{dest.x + i % 3 - 1, dest.z + i / 3 - 1};
            if (!in_world(source)) continue;
            sources[i] = proposals(source);
            any |= !sources[i]->objects.empty();
            guarded = guarded || std::ranges::any_of((*sources[i])[8 - i], &Change::guard);
        }
        if (!any) return;
        Terrain::Cells cells;
        if (guarded) cells = plan_.ground->column(dest);
        for (int i = 0; i < 9; ++i) {
            const auto& edits = sources[i];
            if (!edits || (!guarded && out.empty() && edits->objects.empty())) continue;
            for (const auto& change : (*edits)[8 - i]) {
                const auto n = change.cell;
                if (guarded && !place(cells[n], change)) continue;
                const Site site{base.x + n % 16, base.y + n / 256, base.z + (n / 16) % 16};
                if (plan_.materials[change.state].leaves && change.detail != Change::structural) continue;
                if (!change.object()) out.erase(site);
                else out.insert_or_assign(site, *edits->objects.at(change.detail - 2));
            }
        }
    }
    // Replay every destination in absolute source order, including the
    // neighbouring strip used to find a leaf's nearest supporting log.
    // The strip is built from proposals, never another generated column.
    template<class Visit>
    void visit(Chunk dest, Visit apply) const {
        for (int i = 0; i < 9; ++i) {
            const Chunk source{dest.x + i % 3 - 1, dest.z + i / 3 - 1};
            if (!in_world(source)) continue;
            const auto edits = proposals(source);
            for (const auto& change : (*edits)[8 - i]) apply(change);
        }
    }

    bool place(Slot& before, const Change& change) const {
        const auto& table = plan_.materials;
        const auto after = change.state;
        if (change.detail != Change::structural && table[after].leaves &&
            (table.logs[before] || !(trees::clear(table[before]) || plan_.yields.contains(table[before].name)))) return false;
        // A source column does not see what its neighbours placed. Litter and
        // plants that it put on free ground give way to a trunk standing there.
        if (plan_.biomes.placement && change.detail != Change::structural && table[before].solid &&
            !table[after].solid && !table[after].air && !table[after].fluid()) return false;
        if (change.guard() && !guards_[change.detail - Change::guarded][before]) return false;
        before = after;
        return true;
    }

    void distances(Chunk dest, Terrain::Cells& cells, int low, int high) const {
        const Meter scope("leaf distances", this, dest);
        constexpr int reach = 6;
        constexpr int pad = reach + 1;
        constexpr int width = 16 + pad * 2;
        constexpr int layer = width * width;
        constexpr std::array steps{1, -1, width, -width, layer, -layer};
        const int first = std::max(0, low - reach);
        const int last = std::min(plan_.shape.height - 1, high + reach);
        const int size = layer * (last - first + 3);
        const auto index = [first](int x, int y, int z) {
            return (y - first + 1) * layer + (z + pad) * width + x + pad;
        };
        std::vector<Slot> halo(size);
        // Bare ground cannot support leaves, but can still refuse a write.
        // Distinguish untouched cells from cells explicitly cleared to air.
        std::vector<bool> touched(plan_.biomes.vegetation && !plan_.wooded_ground ? size : 0);
        const auto& materials = plan_.materials;
        std::vector<int> queue;
        for (int dz = -1; dz <= 1; ++dz)
            for (int dx = -1; dx <= 1; ++dx) {
                const Chunk other{dest.x + dx, dest.z + dz};
                if (!in_world(other)) continue;
                if (!dx && !dz) {
                    for (int y = first; y <= last; ++y)
                        for (int z = 0; z < 16; ++z)
                            std::copy_n(cells.begin() + y * 256 + z * 16, 16, halo.begin() + index(0, y, z));
                    continue;
                }
                const auto x0 = std::max(dx * 16, -reach), z0 = std::max(dz * 16, -reach);
                const auto x1 = std::min(dx * 16 + 16, 16 + reach), z1 = std::min(dz * 16 + 16, 16 + reach);
                if (plan_.wooded_ground) {
                    const auto original = plan_.ground->packed(other);
                    std::array<Slot, 256> level;
                    for (int y = first; y <= last; ++y) {
                        original->copy_plane(static_cast<std::size_t>(y), level.data());
                        for (int z = z0; z < z1; ++z)
                            std::copy_n(level.begin() + (z & 15) * 16 + (x0 & 15), x1 - x0, halo.begin() + index(x0, y, z));
                    }
                }
                std::shared_ptr<const gameplay::PackedColumn> substrate;
                visit(other, [&](const Change& change) {
                    const int y = change.cell / 256;
                    if (y < first || y > last) return;
                    const int x = dx * 16 + (change.cell & 15), z = dz * 16 + ((change.cell >> 4) & 15);
                    if (x < x0 || x >= x1 || z < z0 || z >= z1) return;
                    const auto at = index(x, y, z);
                    if (!touched.empty() && !touched[at]) {
                        touched[at] = true;
                        if (change.guard() || materials[change.state].leaves) {
                            if (!substrate) substrate = plan_.ground->packed(other);
                            halo[at] = substrate->at(static_cast<std::size_t>(change.cell));
                        }
                    }
                    place(halo[at], change);
                });
            }
        // The unoccupied one-cell shell terminates propagation on all
        // six sides. Discover each leaf exactly once, by increasing cost.
        std::vector<std::uint8_t> distance(size, 7);
        for (int i = layer; i < size - layer; ++i) {
            if (materials.logs[halo[i]]) {
                queue.push_back(i);
                distance[i] = 0;
            }
        }
        for (std::size_t q = 0; q < queue.size(); ++q) {
            const auto i = queue[q];
            if (distance[i] == reach) continue;
            for (const auto step : steps) {
                const int next = i + step;
                if (distance[next] != 7 || !materials[halo[next]].leaves) continue;
                distance[next] = distance[i] + 1;
                queue.push_back(next);
            }
        }
        for (int y = low; y <= high; ++y)
            for (int z = 0; z < 16; ++z)
                for (int x = 0; x < 16; ++x) {
                    auto& value = cells[y * 256 + z * 16 + x];
                    if (!materials[value].leaves) continue;
                    if (const auto it = materials.distance.find(value); it != materials.distance.end())
                        value = it->second[distance[index(x, y, z)]];
                }
    }

    // The column below, if no source writes to this one.
    std::shared_ptr<const gameplay::PackedColumn> unchanged(Chunk dest) const try {
        for (int i = 0; i < 9; ++i) {
            const Chunk source{dest.x + i % 3 - 1, dest.z + i / 3 - 1};
            if (in_world(source) && !(*proposals(source))[8 - i].empty()) return nullptr;
        }
        return plan_.ground->packed(dest);
    } catch (const std::invalid_argument&) {
        return nullptr; // it fails again in `column`, which has a guard
    } catch (const std::out_of_range&) {
        return nullptr;
    }

    Terrain::Cells column(Chunk dest) const {
        const Meter scope("decorated column", this, dest);
        auto cells = plan_.ground->column(dest);
        int low = plan_.shape.height, high = -1;
        visit(dest, [&](const Change& change) {
            if (!place(cells[change.cell], change)) return;
            if (plan_.materials[change.state].leaves) {
                low = std::min(low, change.cell / 256);
                high = std::max(high, change.cell / 256);
            }
        });
        if (low <= high && !plan_.materials.distance.empty()) distances(dest, cells, low, high);
        return cells;
    }
};
} // namespace

Program prepare_features(const contracts::VersionBundle& bundle, const Terrain::Handle& ground,
                         const BiomeMap& biomes, std::uint64_t seed) {
    Program plan;
    plan.release = bundle.schema.content_release;
    plan.ground = ground;
    plan.seed = seed;
    plan.shape = plan.generated = bundle.world;
    plan.factors = gameplay::decoration::weights(seed);
    plan.biomes = biomes;
    plan.hash = hashed_world_seed(seed);
    plan.official = biomes.official;
    for (auto state : ground->palette()) {
        const auto slot = plan.materials.add(state, true);
        const auto& m = plan.materials[slot];
        if (m.name.ends_with("_log") || m.name.ends_with("_wood")) plan.materials.logs.set(slot);
        plan.wooded_ground |= m.leaves || plan.materials.logs[slot];
    }
    return plan;
}

std::shared_ptr<gameplay::CachePool> proposal_pool() { return std::make_shared<CachePool>(std::size_t{256} << 20); }

Undecorated undecorated(Terrain::Handle source) {
    auto cached = Terrain::cache_columns(source, base_budget);
    return {std::move(source), std::move(cached), std::make_shared<const InitialHeights>()};
}

Terrain::Handle apply_features(const contracts::VersionBundle& bundle, Terrain::Handle ground, Program plan) {
    if (plan.placements.empty()) return ground;
    if (plan.ground == ground) plan.ground = Terrain::cache_columns(ground, column_budget);
    // A trunk provider may have marked an existing terrain slot as a log.
    if (plan.biomes.vegetation)
        for (std::size_t i = 0; i < ground->palette().size(); ++i)
            plan.wooded_ground |= plan.materials.logs[i];
    auto states = std::move(plan.materials.states);
    const bool turns = plan.turns, objects = plan.materials.objects, residents = plan.residents;
    auto loot = std::move(plan.loot_tables);
    auto pass = std::make_shared<Pass>(std::move(plan));
    Terrain::InitialEntities actors;
    if (residents) actors = [pass](Chunk p, std::vector<gameplay::Entity>& out, std::int64_t day_time) {
        pass->residents(p, out, day_time);
    };
    Terrain::InitialBlocks boxes;
    if (objects) boxes = [pass](Chunk p, Terrain::BlockEntities& out) { pass->objects(p, out); };
    Terrain::InitialFluids updates;
    if (turns) updates = [pass](Chunk p, Terrain::FluidUpdates& out) { pass->turns(p, out); };
    auto result = guarded_features(bundle, std::move(ground), std::move(states),
                                  [pass](Chunk p) { return pass->column(p); }, std::move(updates), std::move(boxes),
                                  std::move(actors), std::move(loot));
    return Terrain::with_unchanged(std::move(result), [pass](Chunk p) { return pass->unchanged(p); });
}
Terrain::Handle decorate(const contracts::VersionBundle& bundle, const data::DataPacks& packs, Terrain::Handle ground,
                         const Undecorated& bare, const BiomeMap& biomes, const Schedule& lists, unsigned first, unsigned last,
                         std::uint64_t seed, contracts::WorldShape generated) {
    if (first > last || last > lists.size()) unsupported("decoration stage range");
    auto plan = prepare_features(bundle,ground,biomes,seed);
    // Custom presets have saved columns that count from the build height.
    if (plan.official) plan.generated = generated;
    // Every stage extends the palette of the previous one.
    const auto now = ground->palette(), before = bare.source->palette();
    if (now.size() < before.size() || !std::ranges::equal(now.first(before.size()), before))
        throw std::logic_error("decoration replaced the terrain palette");
    plan.initial = bare.cached;
    plan.initial_heights = bare.heights;
    if (ground == bare.source) plan.ground = bare.cached;
    Compiler compiler{bundle, packs, plan};
    for (unsigned step = first; step < last; ++step) {
        unsigned index{};
        for (auto& entry : feature_order(lists[step])) {
            auto selected = compiler.resource("worldgen/placed_feature", entry.id);
            auto action = compiler.placed(selected, entry.biomes);
            plan.placements.push_back({step, index++, entry.biomes, std::move(action), entry.id});
        }
    }
    return apply_features(bundle,std::move(ground),std::move(plan));
}

} // namespace circuit::server::features
