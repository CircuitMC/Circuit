// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/entity_clock.hpp>
#include "world_store.hpp"
#include "../gameplay/nether_travel.hpp"
#include "../gameplay/storm.hpp"

#ifdef CIRCUIT_BENCH_RESOURCES
#include "../../tools/bench/resources.hpp"
#endif

namespace circuit::runtime::detail {
namespace {
// Same low-bit-first layout as SectionView. Padding at the end of a word
// is unused even when it could hold part of the next index.
void put(std::uint64_t* words, unsigned bits, std::uint32_t index, std::uint16_t slot) {
    const auto per = 64 / bits;
    const auto shift = index % per * bits;
    const auto mask = ((std::uint64_t{1} << bits) - 1) << shift;
    auto& word = words[index / per];
    word = (word & ~mask) | (std::uint64_t{slot} << shift);
}
} // namespace

std::uint16_t Section::slot(std::uint32_t index) const noexcept {
    if (!bits_) return 0;
    const auto per = 64 / bits_;
    const auto shift = index % per * bits_;
    return static_cast<std::uint16_t>((words_[index / per] >> shift) & ((1u << bits_) - 1));
}

bool Section::same_blocks(const Section& other) const noexcept {
    if (!bits_ || !other.bits_) return !bits_ && !other.bits_;
    if (bits_ == other.bits_ && size_ == other.size_ &&
        std::equal(palette_.get(), palette_.get() + size_, other.palette_.get())) {
        const auto per = 64u / bits_;
        const auto words = (cells + per - 1) / per;
        return std::equal(words_.get(), words_.get() + words, other.words_.get());
    }
    // The import order need not match the generator's palette order.
    const auto a = view(), b = other.view();
    for (std::uint32_t i = 0; i < cells; ++i)
        if (a.at(i) != b.at(i)) return false;
    return true;
}

Section Section::clone() const {
    Section result;
    if (!bits_) return result;
    const auto capacity = 1u << bits_;
    const auto per = 64u / bits_;
    const auto words = (cells + per - 1) / per;
    result.palette_ = std::make_unique_for_overwrite<gameplay::BlockState[]>(capacity);
    result.uses_ = std::make_unique<std::uint16_t[]>(capacity);
    result.words_ = std::make_unique_for_overwrite<std::uint64_t[]>(words);
    std::copy_n(palette_.get(), size_, result.palette_.get());
    std::copy_n(uses_.get(), size_, result.uses_.get());
    std::copy_n(words_.get(), words, result.words_.get());
    result.size_ = size_;
    result.random_ticking_ = random_ticking_;
    result.bits_ = bits_;
    return result;
}

void Section::grow() {
    const auto width = bits_ + 1;
    const auto capacity = 1u << width;
    const auto per = 64 / width;
    auto palette = std::make_unique<gameplay::BlockState[]>(capacity);
    auto uses = std::make_unique<std::uint16_t[]>(capacity);
    auto words = std::make_unique<std::uint64_t[]>((cells + per - 1) / per);
    if (bits_) {
        std::copy_n(palette_.get(), size_, palette.get());
        std::copy_n(uses_.get(), size_, uses.get());
        for (std::uint32_t i = 0; i < cells; ++i) put(words.get(), width, i, slot(i));
    } else {
        palette[0] = air;
        uses[0] = cells;
    }
    palette_ = std::move(palette);
    uses_ = std::move(uses);
    words_ = std::move(words);
    bits_ = width;
}

std::uint16_t Section::insert(std::uint16_t old, gameplay::BlockState state) {
    // Recycle dead entries before growing. With 4096 live states the old
    // cell necessarily owns its slot alone, so 12 bits always suffice.
    std::uint16_t next = size_;
    if (bits_) {
        if (uses_[old] == 1) next = old;
        else {
            for (std::uint16_t i = 0; i < size_; ++i)
                if (!uses_[i]) {
                    next = i;
                    break;
                }
        }
    }
    if (next == size_) {
        if (size_ == (1u << bits_)) grow();
        ++size_;
    }
    palette_[next] = state;
    return next;
}

void Section::replace(std::uint32_t index, std::uint16_t old, std::uint16_t next, gameplay::BlockState before, gameplay::BlockState state) {
    --uses_[old];
    ++uses_[next];
    put(words_.get(), bits_, index, next);
    if (gameplay::ticks_section_randomly(before)) --random_ticking_;
    if (gameplay::ticks_section_randomly(state)) ++random_ticking_;
}

void Section::append_blocks(contracts::BlockPos origin, gameplay::LevelDump& level) const {
    if (!bits_) return;
    const auto blocks = view();
    for (int x = 0; x < 16; ++x)
        for (int y = 0; y < 16; ++y)
            for (int z = 0; z < 16; ++z) {
                const auto state = blocks.at(contracts::section_local_index({x, y, z}));
                if (state != air) level.blocks.emplace_back(contracts::BlockPos{origin.x + x, origin.y + y, origin.z + z}, state.raw());
            }
}

using contracts::BlockPos;
using contracts::ChunkPos;
using contracts::Tick;
using contracts::TickList;
using gameplay::ScheduledTick;

namespace {
bool later(const ScheduledTick& a, const ScheduledTick& b) { return gameplay::tick_before(b, a); }
} // namespace
using gameplay::ChunkLevel;
using gameplay::LevelDump;

ColumnStore::Payload& ColumnStore::Column::data() {
    if (!payload) payload = std::make_unique<Payload>();
    return *payload;
}

const Section* ColumnStore::Sections::find(std::int32_t y) const {
    const auto it = std::ranges::lower_bound(entries, y, {}, &Entry::y);
    return it == entries.end() || it->y != y ? nullptr : &it->section;
}

Section* ColumnStore::Sections::find_or_create(std::int32_t y, bool create) {
    auto it = std::ranges::lower_bound(entries, y, {}, &Entry::y);
    if (it == entries.end() || it->y != y) {
        if (!create) return nullptr;
        it = entries.insert(it, Entry{y, {}});
    }
    return &it->section;
}

void ColumnStore::set_flat_terrain(std::span<const std::pair<std::int32_t, gameplay::BlockState>> rows,
                                   std::span<const std::pair<contracts::BlockPos, gameplay::BlockState>> decorations) {
    if (!flat_.entries.empty()) throw std::logic_error("flat terrain already installed");
    Sections terrain;
    std::optional<std::int32_t> previous;
    for (const auto& [y, state] : rows) {
        if (!shape_.contains_y(y) || (previous && *previous >= y) || state.is_air() || state.is_unloaded())
            throw std::invalid_argument("invalid flat terrain row");
        auto* section = terrain.find_or_create(y >> 4, true);
        const auto first = contracts::section_local_index({0, y, 0});
        for (std::uint32_t i = first; i < first + 256; ++i) section->restore_cell(i, state);
        previous = y;
    }
    std::optional<contracts::BlockPos> last;
    for (const auto& [p, state] : decorations) {
        if (!previous || p.y <= *previous || !shape_.contains_y(p.y) || contracts::chunk_of(p) != ChunkPos{} ||
            (last && *last >= p) || state.is_air() || state.is_unloaded())
            throw std::invalid_argument("invalid flat decoration");
        terrain.find_or_create(p.y >> 4, true)->restore_cell(contracts::section_local_index(p), state);
        last = p;
    }
    flat_ = std::move(terrain);
    if (flat_.entries.empty()) return;
    for (auto& [pos, column] : columns_) {
        // A missing saved section means air, even below the surface.
        // Such columns cannot fall back to the template on a miss.
        auto& saved = column.blocks.entries;
        if (saved.size() < flat_.entries.size() ||
            !std::ranges::all_of(flat_.entries, [&](const auto& e) { return column.blocks.find(e.y); }))
            continue;
        column.generated = true;
        std::erase_if(saved, [&](const auto& e) {
            const auto* section = flat_.find(e.y);
            return section && e.section.same_blocks(*section);
        });
    }
}

inline void ColumnStore::visit([[maybe_unused]] ChunkPos pos) const {
#ifdef CIRCUIT_BENCH_RESOURCES
    if (auto* r = bench::Resources::active) r->visit({dimension_, pos});
#endif
}

ColumnStore::Entities& ColumnStore::entities(ChunkPos pos) {
    touch(pos);
    visit(pos);
    const auto it = columns_.find(pos);
    return it == columns_.end() ? awaiting_[pos] : it->second.data().entities;
}

ColumnStore::ColumnStore(contracts::WorldShape shape, const LevelDump& initial, Import mode)
    : shape_(shape), dimension_(initial.dimension) {
    if (shape.min_y % 16 || shape.height <= 0 || shape.height % 16 || shape.min_y > INT32_MAX - shape.height)
        throw std::invalid_argument("invalid section range");
    if (mode == Import::all) {
        pending_structures_ = initial.pending_structures;
        if (pending_structures_.size() > gameplay::PendingStructureColumn::max_columns)
            throw std::invalid_argument("too many unfinished columns");
        for (const auto& [pos, data] : pending_structures_) {
            if (data.bytes().size() > gameplay::PendingStructureColumn::max_total - pending_bytes_)
                throw std::invalid_argument("excessive unfinished column bytes");
            pending_bytes_ += data.bytes().size();
            if (!data.structures().starts().empty()) structure_origins_.emplace(pos, data.structures());
        }
    }
    columns_.reserve(initial.chunks.size());
    for (const auto& record : initial.chunks) {
        visit(record.pos);
        constexpr auto bound = contracts::world_border / 16;
        if (record.pos.x < -bound || record.pos.x >= bound || record.pos.z < -bound || record.pos.z >= bound)
            throw std::invalid_argument("column outside world border");
        if (pending_structures_.contains(record.pos)) throw std::invalid_argument("duplicate pending column");
        if (!record.biomes.accepts(dimension_)) throw std::invalid_argument("biomes for another dimension");
        if (record.level != gameplay::status_of(record.load)) throw std::invalid_argument("inconsistent load level");
        auto [it, inserted] = columns_.try_emplace(record.pos);
        if (!inserted) throw std::invalid_argument("duplicate column");
        auto& stored = it->second.record;
        stored = record;
        if (mode == Import::all && !record.structures.starts().empty())
            structure_origins_.emplace(record.pos, record.structures);
        if (stored.level == ChunkLevel::unloaded) stored.load = stored.simulation = contracts::unloaded_level;
    }
    for (const auto& [pos, raw] : initial.blocks) {
        const auto state = gameplay::BlockState::decode(raw);
        if (!state) throw std::invalid_argument("invalid block state");
        if (*state == gameplay::blocks::air()) continue;
        owner(pos).blocks.find_or_create(pos.y >> 4, true)->restore_cell(contracts::section_local_index(pos), *state);
    }
    if (mode == Import::light_blocks) return;
    for (const auto& entry : initial.block_entities)
        owner(entry.first).data().block_entities.emplace_back(entry.first, std::make_unique<gameplay::BlockEntity>(entry.second));
    for (const auto& entity : initial.entities) {
        // Entities can fall below the build height. Only X and Z choose
        // the column, using floor division even for negative fractions.
        if (!contracts::within_border(entity.position)) throw std::invalid_argument("invalid entity position");
        const auto cell = contracts::block_of({entity.position.x, 0, entity.position.z});
        const auto pos = contracts::chunk_of(cell);
        const auto* column = record(pos);
        if (!column && (entity.tick_count || !std::ranges::any_of(contracts::horizontal_directions, [&](auto d) {
                return record(contracts::chunk_of(cell.relative(d))) != nullptr;
            }))) throw std::invalid_argument("entity in unknown column");
        if (entity.returns && (!column || column->level == ChunkLevel::unloaded))
            throw std::invalid_argument("return outside loaded column");
        if (entity.returns) returning_.insert(pos);
        entities(pos).push_back(std::make_unique<gameplay::Entity>(entity));
    }
    for (const auto& [pos, column] : columns_)
        if (column.record.resumes) resumes_.emplace(column.record.resumes, pos);
    for (const auto& pending : initial.ticks) {
        if (pending.list != TickList::block && pending.list != TickList::fluid)
            throw std::invalid_argument("invalid tick list");
        schedule(pending.list, pending.tick);
    }
    for (const auto& entry : initial.turn_offs) owner(entry.first).data().turn_offs.push_back(entry);
}

ColumnStore::Column& ColumnStore::owner(BlockPos pos) {
    visit(contracts::chunk_of(pos));
    if (!shape_.contains_y(pos.y) || !contracts::within_border(pos)) throw std::out_of_range("position outside world");
    const auto it = columns_.find(contracts::chunk_of(pos));
    if (it == columns_.end()) throw std::invalid_argument("unknown column");
    return it->second;
}

const ColumnStore::Column* ColumnStore::loaded(ChunkPos pos) const {
    visit(pos);
    const auto it = columns_.find(pos);
    if (it == columns_.end() || it->second.record.level == ChunkLevel::unloaded) return nullptr;
    return &it->second;
}

bool ColumnStore::inhabit(ChunkPos pos) {
    visit(pos);
    auto& age = columns_.at(pos).record.inhabited_time;
    if (age == INT64_MAX) return false;
    ++age;
    return true;
}

const LevelDump::Chunk* ColumnStore::record(ChunkPos pos) const {
    visit(pos);
    const auto it = columns_.find(pos);
    return it == columns_.end() ? nullptr : &it->second.record;
}

ColumnStore::Payload* ColumnStore::payload(ChunkPos pos) {
    visit(pos);
    const auto it = columns_.find(pos);
    return it == columns_.end() ? nullptr : it->second.payload.get();
}

ColumnStore::Payload& ColumnStore::ensure_payload(ChunkPos pos) {
    touch(pos);
    visit(pos);
    auto& column = columns_.at(pos);
    if (column.record.level == ChunkLevel::unloaded) throw std::logic_error("write to saved column");
    return column.data();
}

std::vector<BlockPos> ColumnStore::lightning_rods(ChunkPos low, ChunkPos high) const {
    return find_blocks(low, high, gameplay::detail::lightning_rod);
}

std::vector<BlockPos> ColumnStore::find_blocks(ChunkPos low, ChunkPos high,
                                              bool (*matches)(gameplay::BlockState)) const {
    std::vector<BlockPos> found;
    for (int x = low.x; x <= high.x; ++x) for (int z = low.z; z <= high.z; ++z) {
        const ChunkPos pos{x, z};
        const auto* column = loaded(pos);
        if (!column) continue;
        const auto inspect = [&](const Entry& entry) {
            // Test live palette slots first. Skip sections with no matching cells.
            if (!entry.section.includes_if(matches)) return;
            const auto origin = contracts::chunk_origin(pos, entry.y * 16);
            const auto view = entry.section.view();
            for (std::uint32_t i = 0; i != 4096; ++i)
                if (matches(view.at(i)))
                    found.push_back({origin.x + int(i & 15), origin.y + int(i >> 8), origin.z + int((i >> 4) & 15)});
        };
        if (column->generated)
            for (const auto& entry : flat_.entries)
                if (!column->blocks.find(entry.y)) inspect(entry);
        for (const auto& entry : column->blocks.entries) inspect(entry);
    }
    return found;
}

void ColumnStore::find_portal(gameplay::detail::PortalSearch& search) const {
    using contracts::Direction;
    const auto east = gameplay::detail::nether_portal(Direction::east);
    const auto south = gameplay::detail::nether_portal(Direction::south);
    const auto center = search.target();
    const auto radius = search.radius();
    const auto low = contracts::chunk_of({center.x - radius, 0, center.z - radius});
    const auto high = contracts::chunk_of({center.x + radius, 0, center.z + radius});
    // Only read existing columns. An unloaded column retains its
    // sections and need not be promoted just to try a portal link.
    for (int x = low.x; x <= high.x; ++x) for (int z = low.z; z <= high.z; ++z) {
        const ChunkPos pos{x, z};
        visit(pos);
        const auto found = columns_.find(pos);
        if (found == columns_.end()) continue;
        const auto& column = found->second;
        const auto inspect = [&](const Entry& entry) {
            if (!entry.section.includes(east, south)) return;
            const auto origin = contracts::chunk_origin(pos, entry.y * 16);
            const auto blocks = entry.section.view();
            for (std::uint32_t i = 0; i != 4096; ++i) {
                const auto cell = blocks.at(i);
                if (cell == east || cell == south)
                    search.consider({origin.x + int(i & 15), origin.y + int(i >> 8), origin.z + int((i >> 4) & 15)});
            }
        };
        if (column.generated)
            for (const auto& entry : flat_.entries)
                if (!column.blocks.find(entry.y)) inspect(entry);
        for (const auto& entry : column.blocks.entries) inspect(entry);
    }
}

std::optional<std::int32_t> ColumnStore::column_top(std::int32_t x, std::int32_t z) const {
    const BlockPos base{x, shape_.min_y, z};
    if (!contracts::within_border(base)) return {};
    const auto* column = loaded(contracts::chunk_of(base));
    if (!column) return {};
    // Both lists are sorted by section height. A private section always
    // shadows a shared one at the same height, including after a clear.
    auto own = column->blocks.entries.rbegin();
    auto shared = column->generated ? flat_.entries.rbegin() : flat_.entries.rend();
    while (own != column->blocks.entries.rend() || shared != flat_.entries.rend()) {
        const bool local = shared == flat_.entries.rend() ||
                           (own != column->blocks.entries.rend() && own->y >= shared->y);
        const auto& entry = local ? *own++ : *shared++;
        if (local && shared != flat_.entries.rend() && shared->y == entry.y) ++shared;
        const auto view = entry.section.view();
        for (int y = entry.y * 16 + 15; y >= entry.y * 16; --y)
            if (!view.at(contracts::section_local_index({x, y, z})).is_air()) return y;
    }
    return shape_.min_y - 1;
}

const Section* ColumnStore::readable(BlockPos pos) const {
    if (!shape_.contains_y(pos.y) || !contracts::within_border(pos)) return nullptr;
    const auto* column = loaded(contracts::chunk_of(pos));
    if (!column) return nullptr;
    const auto y = pos.y >> 4;
    if (const auto* own = column->blocks.find(y)) return own;
    if (column->generated)
        if (const auto* shared = flat_.find(y)) return shared;
    static const Section air;
    return &air;
}

std::optional<std::uint32_t> ColumnStore::light_coverage(ChunkPos pos) const {
    if (shape_.sections() > 30) return {};
    std::uint32_t mask = 0;
    const auto add = [&](const Entry& entry) {
        const auto index = entry.y - (shape_.min_y >> 4);
        if (entry.section.has_blocks()) mask |= std::uint32_t{7} << index;
    };
    for (int dz = -1; dz <= 1; ++dz)
        for (int dx = -1; dx <= 1; ++dx) {
            const auto* column = loaded({pos.x + dx, pos.z + dz});
            if (!column) return {};
            for (const auto& entry : column->blocks.entries) add(entry);
            if (column->generated)
                for (const auto& entry : flat_.entries)
                    if (!column->blocks.find(entry.y)) add(entry);
        }
    return mask;
}

std::optional<gameplay::SectionView> ColumnStore::section(BlockPos pos) const {
    if (const auto* s = readable(pos)) return s->view();
    return std::nullopt;
}

bool ColumnStore::ticks_randomly(BlockPos pos) const {
    const auto* s = readable(pos);
    return s && s->ticks_randomly();
}

std::optional<contracts::Generation> ColumnStore::generation(ChunkPos pos) const {
    if (const auto* column = loaded(pos)) return contracts::Generation{column->record.generation};
    return std::nullopt;
}

void ColumnStore::index(const Column& column, bool add) {
    if (!column.payload || column.record.resumes || !gameplay::block_ticking(column.record.simulation)) return;
    for (std::size_t i = 0; i < ready_.size(); ++i) {
        const auto& heap = column.payload->ticks[i];
        if (heap.empty()) continue;
        if (add) ready_[i].insert(heap.front());
        else ready_[i].erase(heap.front());
    }
}

void ColumnStore::resume(Tick now) {
    while (!resumes_.empty() && resumes_.begin()->first <= now) {
        const auto pos = resumes_.begin()->second;
        resumes_.erase(resumes_.begin());
        visit(pos);
        auto& column = columns_.at(pos);
        touch(pos);
        column.record.resumes = 0;
        index(column, true);
    }
}

void ColumnStore::schedule(TickList list, ScheduledTick tick) {
    auto& column = owner(tick.pos);
    touch(contracts::chunk_of(tick.pos));
    const auto i = static_cast<std::size_t>(list);
    auto& heap = column.data().ticks.at(i);
    const bool replace = !column.record.resumes && gameplay::block_ticking(column.record.simulation)
                      && (heap.empty() || gameplay::tick_before(tick, heap.front()));
    if (replace && !heap.empty()) ready_[i].erase(heap.front());
    heap.push_back(tick);
    std::ranges::push_heap(heap, later);
    if (replace) ready_[i].insert(heap.front());
}

std::vector<ScheduledTick> ColumnStore::drain(TickList list, Tick now, std::size_t limit) {
    const auto i = static_cast<std::size_t>(list);
    auto& heads = ready_.at(i);
    std::vector<ScheduledTick> due;
    while (due.size() < limit && !heads.empty() && heads.begin()->due <= now) {
        auto head = heads.extract(heads.begin());
        due.push_back(head.value());
        touch(contracts::chunk_of(head.value().pos));
        auto& heap = owner(head.value().pos).payload->ticks[i];
        std::ranges::pop_heap(heap, later);
        heap.pop_back();
        if (!heap.empty()) {
            head.value() = heap.front();
            heads.insert(std::move(head));
        }
    }
    return due;
}

bool ColumnStore::claim_map_target(const contracts::VersionBundle& bundle,
                                   const gameplay::StructureProgram& source, const gameplay::MapTarget& target) {
    const auto pos = target.origin;
    if (const auto c = columns_.find(pos); c != columns_.end()) {
        auto next = c->second.record.structures.claim(bundle, target);
        if (!next) return false;
        c->second.record.structures = std::move(*next);
        structure_origins_.insert_or_assign(pos, c->second.record.structures);
    } else {
        if (!source.claim_pending(bundle, target, pending_structures_, pending_bytes_)) return false;
        structure_origins_.insert_or_assign(pos, pending_structures_.at(pos).structures());
    }
    touch(pos);
    return true;
}

std::optional<std::size_t> ColumnStore::pending_after(
    ChunkPos pos, const gameplay::StructureBirth& birth) const {
    for (const auto& [key, value] : birth.origins)
        if (columns_.contains(key)) return {};
    for (const auto& [key, change] : birth.adjustments) {
        const auto it = structure_origins_.find(key);
        if (!change.after || it == structure_origins_.end() || it->second != change.before) return {};
        if (const auto old = pending_structures_.find(key); old != pending_structures_.end()) {
            if (old->second.structures() != change.before || change.pending.structures() != change.after ||
                change.pending.bytes().size() != old->second.bytes().size()) return {};
        } else if (const auto* full = record(key); !full || full->structures != change.before ||
                   !change.pending.bytes().empty()) return {};
    }
    return birth.pending_size(pos, pending_structures_, pending_bytes_);
}

void ColumnStore::set_levels(ChunkPos pos, gameplay::ChunkLevels levels, Tick now,
                             const std::function<void()>& drop_cursor, bool live_columns,
                             const gameplay::Terrain* terrain, gameplay::Terrain::FluidUpdates* pending,
                             std::uint64_t* next_order, gameplay::StructureBirth* birth) {
    if (pending) pending->clear();
    visit(pos);
    const auto next = gameplay::status_of(levels.load);
    auto it = columns_.find(pos);
    if (it == columns_.end()) {
        if (next == ChunkLevel::unloaded) return;
        if (!birth && pending_structures_.contains(pos))
            throw std::runtime_error("unfinished structure column requires its generation stage");
        const auto bytes = birth ? pending_after(pos, *birth) : std::optional{pending_bytes_};
        if (!bytes) throw std::logic_error("invalid structure transition");
        Sections fresh;
        gameplay::Terrain::BlockEntities objects;
        if (birth && !birth->objects.empty()) {
            if (terrain || !next_order || birth->objects.size() > UINT64_MAX - *next_order)
                throw std::logic_error("strict: incompatible structure objects or exhausted order");
            for (const auto& [point,device] : birth->objects) objects.emplace(point,device.initial());
        }
        if (terrain) {
            // Finish every section before making the new column visible.
            // The source has checked all palette slots and the full height.
            const auto shape = terrain->shape();
            if (shape.min_y != shape_.min_y || shape.height != shape_.height || !flat_.entries.empty())
                throw std::logic_error("unexpected spatial terrain source");
            const auto columns = terrain->column(pos, pending);
            objects = terrain->initial_blocks(pos, columns);
            if (!objects.empty() && (!next_order || objects.size() > UINT64_MAX - *next_order))
                throw std::overflow_error("strict: exhausted generated block entity order");
            const auto palette = terrain->palette();
            for (int dy = 0; dy < shape_.sections(); ++dy) {
                const auto* cells = columns.data() + dy * 4096;
                const auto* at = std::find_if(cells, cells + 4096, [](gameplay::Terrain::MaterialId slot) { return slot != 0; });
                if (at == cells + 4096) continue;
                auto* section = fresh.find_or_create((shape_.min_y >> 4) + dy, true);
                for (; at < cells + 4096; ++at)
                    if (*at) section->restore_cell(static_cast<std::uint32_t>(at - cells), palette[*at]);
            }
        }
        touch(pos);
        auto& column = columns_.try_emplace(pos).first->second;
        column.blocks = std::move(fresh);
        for (auto& [p, object] : objects) {
            object.order = (*next_order)++;
            column.data().block_entities.emplace_back(p, std::make_unique<gameplay::BlockEntity>(std::move(object)));
        }
        column.record = {pos, 0, next, levels.load, levels.simulation};
        if (birth) {
            // Replacing a stage record must also replace the sparse origin
            // view. It may now carry references that were absent at starts.
            pending_structures_.erase(pos);
            if (!birth->index.starts().empty()) structure_origins_.insert_or_assign(pos, birth->index);
            else structure_origins_.erase(pos);
            column.record.structures = std::move(birth->index);
            for (const auto& [key, origin] : birth->origins)
                structure_origins_.emplace(key, origin.structures());
            pending_structures_.merge(birth->origins);
            for (auto& [key, change] : birth->adjustments) {
                structure_origins_.at(key) = change.after;
                if (!change.pending.bytes().empty()) pending_structures_.at(key) = std::move(change.pending);
                else {
                    touch(key);
                    columns_.at(key).record.structures = std::move(change.after);
                }
            }
            pending_bytes_ = *bytes;
        }
        column.generated = !flat_.entries.empty();
        if (auto waiting = awaiting_.extract(pos)) column.data().entities = std::move(waiting.mapped());
        return;
    }

    auto& column = it->second;
    auto& record = column.record;
    if (record.level == ChunkLevel::unloaded) {
        if (next == ChunkLevel::unloaded) return;
        const auto generation = contracts::Generation{record.generation}.next();
        if (!generation) throw std::overflow_error("chunk generation exhausted");
        touch(pos);
        if (column.payload) {
            for (auto& heap : column.payload->ticks) {
                for (auto& t : heap) t.due = gameplay::reload_shift(t.due, record.saved_at, now);
                // Clamping overdue ticks can turn different due times into a tie.
                std::ranges::make_heap(heap, later);
            }
            for (auto& entity : column.payload->entities) entity->returns = now + gameplay::entity_return;
            if (!column.payload->entities.empty()) returning_.insert(pos);
        }
        record = {pos, generation->value, next, levels.load, levels.simulation, 0, now + gameplay::reload_resume,
                  record.biomes, record.inhabited_time, record.structures};
        resumes_.emplace(record.resumes, pos);
        return;
    }
    if (record.load == levels.load && record.simulation == levels.simulation) return;
    drop_cursor();
    touch(pos);
    index(column, false);
    if (next == ChunkLevel::unloaded) {
        if (record.resumes) resumes_.erase({record.resumes, pos});
        returning_.erase(pos);
        if (column.payload)
            for (auto& entity : column.payload->entities) entity->returns = 0;
        record = {pos, record.generation, next, contracts::unloaded_level, contracts::unloaded_level, live_columns ? now : now + 1, 0,
                  record.biomes, record.inhabited_time, record.structures};
    } else {
        record.level = next;
        record.load = levels.load;
        record.simulation = levels.simulation;
        index(column, true);
    }
}

void ColumnStore::return_entities(const contracts::VersionBundle& bundle, Tick now, std::uint64_t& next_id,
                                  const std::function<void(contracts::EntityId, const gameplay::Entity&)>& observe) {
    std::vector<std::pair<ChunkPos, gameplay::Entity*>> due;
    for (auto pos : returning_) {
        visit(pos);
        for (auto& e : columns_.at(pos).payload->entities)
            if (e->returns && e->returns <= now) due.emplace_back(pos, e.get());
    }
    if (due.size() > UINT64_MAX - next_id) throw std::overflow_error("entity IDs exhausted");
    std::ranges::sort(due, {}, [](const auto& entry) { return std::pair{entry.first, entry.second->id}; });
    for (auto& entry : due) {
        touch(entry.first);
        auto& entity = *entry.second;
        const auto old = entity.id;
        entity.id = {next_id++};
        entity.returns = 0;
        gameplay::restart_entity_clock(entity, bundle);
        if (entity.undead_family()) entity.undead().activity.idle_ticks = 0;
        else if (entity.kind == gameplay::EntityKind::endermite) entity.endermite().activity.idle_ticks = 0;
        else if (entity.kind == gameplay::EntityKind::creeper) {
            // Only a true unload gives this identity a fresh running ID.
            // Hot checkpoint recovery retains the in-progress countdown.
            auto& creeper = entity.creeper();
            creeper.swell = 0;
            creeper.swell_dir = -1;
            creeper.activity.idle_ticks = 0;
        } else if (entity.fish_family()) {
            entity.fish().activity = {};
            entity.fish().idle_ticks = 0;
        }
        entity.contact = {};
        observe(old, entity);
    }
    if (!returning_.empty()) std::erase_if(returning_, [&](ChunkPos pos) {
        return std::ranges::none_of(columns_.at(pos).payload->entities, [](const auto& e) { return e->returns; });
    });
}

void ColumnStore::append_column(LevelDump& level, ChunkPos pos, Tick now) const {
    visit(pos);
    const auto it = columns_.find(pos);
    if (it == columns_.end()) {
        if (auto waiting = awaiting_.find(pos); waiting != awaiting_.end())
            for (const auto& e : waiting->second) level.entities.push_back(*e);
        return;
    }
    const auto& column = it->second;
    auto record = column.record;
    if (record.resumes <= now) record.resumes = 0;
    level.chunks.push_back(record);
    const auto append = [&](const Entry& entry) {
        entry.section.append_blocks(contracts::chunk_origin(pos, entry.y * 16), level);
    };
    if (column.generated)
        for (const auto& entry : flat_.entries)
            if (!column.blocks.find(entry.y)) append(entry);
    for (const auto& entry : column.blocks.entries) append(entry);
    if (!column.payload) return;
    const auto& data = *column.payload;
    for (const auto& [at, be] : data.block_entities) level.block_entities.emplace_back(at, *be);
    for (const auto& entity : data.entities) level.entities.push_back(*entity);
    for (std::size_t i = 0; i < data.ticks.size(); ++i)
        for (const auto& tick : data.ticks[i]) level.ticks.push_back({static_cast<TickList>(i), tick});
    level.turn_offs.insert(level.turn_offs.end(), data.turn_offs.begin(), data.turn_offs.end());
}

void ColumnStore::append_to(LevelDump& level, Tick now) const {
    level.pending_structures = pending_structures_;
    level.chunks.reserve(level.chunks.size() + columns_.size());
    for (const auto& [pos, entries] : awaiting_) append_column(level, pos, now);
    for (const auto& [pos, column] : columns_) append_column(level, pos, now);
}

void ColumnStore::refresh(LevelDump& dst, const LevelDump& previous, Tick now) const {
    dst.pending_structures = pending_structures_;
    // Both ends of a move are touched. Remove the old payload by its
    // previous owner before reading the new payload, even across unloads.
    const auto retain = [&](auto& target, const auto& source, auto column) {
        target.reserve(source.size());
        for (const auto& value : source)
            if (!modified_.contains(column(value))) target.push_back(value);
    };
    const auto at = [](const auto& value) { return contracts::chunk_of(value.first); };
    retain(dst.chunks, previous.chunks, [](const auto& c) { return c.pos; });
    retain(dst.blocks, previous.blocks, at);
    retain(dst.block_entities, previous.block_entities, at);
    retain(dst.turn_offs, previous.turn_offs, at);
    retain(dst.ticks, previous.ticks, [](const auto& p) { return contracts::chunk_of(p.tick.pos); });
    retain(dst.entities, previous.entities, [](const auto& e) {
        return contracts::chunk_of(contracts::block_of(e.position));
    });
    for (auto pos : modified_) append_column(dst, pos, now);
}

} // namespace circuit::runtime::detail
