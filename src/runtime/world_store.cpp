// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/entity_clock.hpp>
#include "../gameplay/generated_column.hpp"
#include "world_store.hpp"
#include "../gameplay/nether_travel.hpp"
#include "../gameplay/entity_travel.hpp"
#include "../gameplay/section_place.hpp"
#include "../gameplay/places.hpp"
#include "../gameplay/storm.hpp"
#include <bit>
#include <format>
#include <tuple>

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
    result.palette_ = std::make_shared_for_overwrite<gameplay::BlockState[]>(capacity);
    result.uses_ = std::make_shared<std::uint16_t[]>(capacity);
    result.words_ = std::make_shared_for_overwrite<std::uint64_t[]>(words);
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
    auto palette = std::make_shared<gameplay::BlockState[]>(capacity);
    auto uses = std::make_shared<std::uint16_t[]>(capacity);
    auto words = std::make_shared<std::uint64_t[]>((cells + per - 1) / per);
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
    if (decorations.empty()) {
        layers_.resize(rows.back().first - shape_.min_y + 1, gameplay::blocks::air());
        for (const auto& [y, state] : rows) layers_[y - shape_.min_y] = state;
    }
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

std::span<const gameplay::BlockState> ColumnStore::common_layers(std::span<const ChunkPos> area) const {
    if (layers_.empty()) return {};
    for (const auto pos : area) {
        const auto* column = loaded(pos);
        if (!column || !column->generated || !column->blocks.entries.empty()) return {};
    }
    return layers_;
}

inline void ColumnStore::visit([[maybe_unused]] ChunkPos pos) const {
#ifdef CIRCUIT_BENCH_RESOURCES
    if (auto* r = bench::Resources::active) r->visit({dimension_, pos});
#endif
}

ColumnStore::Entities& ColumnStore::entities(ChunkPos pos) {
    touch(pos);
    visit(pos);
    auto* column = find_column(pos);
    return column ? column->data().entities : awaiting_[pos];
}

ColumnStore::ColumnStore(contracts::WorldShape shape, const LevelDump& initial, Import mode, const std::atomic<bool>* interrupt)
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
        poll(interrupt);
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
        poll(interrupt);
        const auto state = gameplay::BlockState::decode(raw);
        if (!state) throw std::invalid_argument("invalid block state");
        if (*state == gameplay::blocks::air()) continue;
        owner(pos).blocks.find_or_create(pos.y >> 4, true)->restore_cell(contracts::section_local_index(pos), *state);
    }
    if (mode == Import::light_blocks) return;
    for (const auto& entry : initial.block_entities)
        owner(entry.first).data().block_entities.emplace_back(entry.first, std::make_unique<gameplay::BlockEntity>(entry.second));
    for (const auto& entity : initial.entities) {
        poll(interrupt);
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

ColumnStore::Column* ColumnStore::search_column(ChunkPos pos) const {
    if (!recent_.empty())
        for (const auto& entry : bucket(pos).entries)
            if (entry.column && entry.pos == pos) {
                near(pos) = entry;
                return entry.column;
            }
    const auto it = columns_.find(pos);
    if (it == columns_.end()) return nullptr;
    // The map is only const here; its columns belong to the store.
    auto* column = const_cast<Column*>(&it->second);
    near(pos) = {pos, column};
    // Aim for two entries per column, up to 1 MiB per store. Growing
    // changes the bucket mask, so let the next reads refill the cache.
    constexpr std::size_t limit = (1 << 20) / sizeof(Bucket);
    if (columns_.size() > near_.size() && columns_.size() > 2 * recent_.size() && recent_.size() < limit)
        recent_ = std::vector<Bucket>(std::bit_ceil(std::min(limit, (columns_.size() + 1) / 2)));
    if (!recent_.empty()) {
        auto& entries = bucket(pos).entries;
        std::shift_right(entries.begin(), entries.end(), 1);
        entries.front() = {pos, column};
    }
    return column;
}

void ColumnStore::forget(ChunkPos pos) {
    near(pos) = {};
    if (!recent_.empty())
        for (auto& entry : bucket(pos).entries)
            if (entry.pos == pos) entry = {};
    columns_.erase(pos);
}

const ColumnStore::Column* ColumnStore::loaded(ChunkPos pos) const {
    visit(pos);
    const auto* column = find_column(pos);
    return column && column->record.level != ChunkLevel::unloaded ? column : nullptr;
}

bool ColumnStore::inhabit(ChunkPos pos) {
    visit(pos);
    auto& age = columns_.at(pos).record.inhabited_time;
    if (age == INT64_MAX) return false;
    ++age;
    if (tracked_) inhabited_.push_back(pos);
    return true;
}

void ColumnStore::set_biomes(ChunkPos pos, gameplay::ColumnBiomes biomes) {
    if (!biomes.accepts(dimension_)) throw std::invalid_argument("biomes for another dimension");
    touch(pos);
    columns_.at(pos).record.biomes = std::move(biomes);
}

const LevelDump::Chunk* ColumnStore::record(ChunkPos pos) const {
    visit(pos);
    const auto* column = find_column(pos);
    return column ? &column->record : nullptr;
}

ColumnStore::Payload* ColumnStore::payload(ChunkPos pos) {
    visit(pos);
    const auto* column = find_column(pos);
    return column ? column->payload.get() : nullptr;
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
            const auto origin = contracts::chunk_origin(pos, entry.y * 16);
            entry.section.visit(matches, [&](std::uint32_t i) {
                found.push_back({origin.x + int(i & 15), origin.y + int(i >> 8), origin.z + int((i >> 4) & 15)});
            });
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

void ColumnStore::find_place(gameplay::places::Search& search) const {
    const auto low = search.low(), high = search.high();
    for (int x = low.x; x <= high.x; ++x) for (int z = low.z; z <= high.z; ++z) {
        const ChunkPos pos{x, z};
        visit(pos);
        const auto found = columns_.find(pos);
        if (found == columns_.end()) continue;
        for (const auto& entry : found->second.blocks.entries) {
            const auto origin = contracts::chunk_origin(pos, entry.y * 16);
            const auto blocks = entry.section.view();
            entry.section.visit([&](gameplay::BlockState s) { return search.wants(s); }, [&](std::uint32_t i) {
                search.consider({origin.x + int(i & 15), origin.y + int(i >> 8), origin.z + int((i >> 4) & 15)}, blocks.at(i));
            });
        }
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

bool ColumnStore::holds(BlockPos pos, std::uint32_t first, std::uint32_t last) const {
    const auto* s = readable(pos);
    return s && s->holds(first, last);
}

std::int32_t ColumnStore::next_random_section(ChunkPos pos, std::int32_t first) const {
    const auto end = shape_.sections();
    if (first >= end || !contracts::within_border(contracts::chunk_origin(pos))) return end;
    const auto* column = loaded(pos);
    if (!column) return end;
    const auto base = shape_.min_y >> 4;
    const auto& own = column->blocks.entries;
    auto it = std::ranges::lower_bound(own, base + first, {}, &Entry::y);
    while (it != own.end() && !it->section.ticks_randomly()) ++it;
    const auto next = it == own.end() ? end : it->y - base;
    if (column->generated) {
        // A private section shadows even a ticking row of the template.
        for (const auto& entry : flat_.entries) {
            if (entry.y >= base + next) break;
            if (entry.y >= base + first && entry.section.ticks_randomly() && !column->blocks.find(entry.y))
                return entry.y - base;
        }
    }
    return next;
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
    if (columns_.contains(pos)) touch(pos); // the origin need not be loaded
    if (const auto c = columns_.find(pos); c != columns_.end()) {
        auto next = c->second.record.structures.claim(bundle, target);
        if (!next) return false;
        c->second.record.structures = std::move(*next);
        structure_origins_.insert_or_assign(pos, c->second.record.structures);
    } else {
        edit_pending();
        if (!source.claim_pending(bundle, target, pending_structures_, pending_bytes_)) return false;
        structure_origins_.insert_or_assign(pos, pending_structures_.at(pos).structures());
    }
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
                             const gameplay::Terrain* terrain, gameplay::GeneratedColumn* generated,
                             std::uint64_t* next_order, gameplay::StructureBirth* birth) {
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
            if (!generated || shape.min_y != shape_.min_y || shape.height != shape_.height || !flat_.entries.empty())
                throw std::logic_error("unexpected spatial terrain source");
            const auto& columns = generated->cells;
            objects = std::move(generated->objects);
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
            if (pending_structures_.contains(pos) || !birth->origins.empty() || !birth->adjustments.empty()) edit_pending();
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

void ColumnStore::save_moving_blocks(ChunkPos pos, const contracts::VersionBundle& bundle) {
    visit(pos);
    if (auto& payload = columns_.at(pos).payload)
        for (auto& [p, e] : payload->block_entities) gameplay::save_moving_block(*e, bundle);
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
    if (bundle.rules->id != contracts::portal_rules)
        std::ranges::sort(due, {}, [](const auto& entry) { return std::pair{entry.first, entry.second->id}; });
    else if (!due.empty()) {
        // As the column lists them. A rider is saved inside its vehicle and
        // comes back right after it.
        std::ranges::sort(due, {}, [](const auto& entry) {
            return std::pair{entry.first, gameplay::detail::saved_rank(*entry.second)};
        });
        std::map<contracts::EntityId, std::pair<ChunkPos, gameplay::Entity*>> riders;
        for (const auto& entry : due)
            for (const auto id : gameplay::detail::travel::riders(*entry.second)) riders.try_emplace(id);
        for (const auto& entry : due)
            if (const auto it = riders.find(entry.second->id); it != riders.end()) it->second = entry;
        std::vector<std::pair<ChunkPos, gameplay::Entity*>> list;
        list.reserve(due.size());
        const auto add = [&](auto& self, const auto& entry) -> void {
            list.push_back(entry);
            for (const auto id : gameplay::detail::travel::riders(*entry.second))
                if (const auto& rider = riders.at(id); rider.second) self(self, rider);
        };
        for (const auto& entry : due)
            if (!riders.contains(entry.second->id)) add(add, entry);
        if (list.size() != due.size()) throw std::logic_error("strict: riders without their vehicle");
        due = std::move(list);
    }
    for (auto& entry : due) {
        touch(entry.first);
        auto& entity = *entry.second;
        const auto old = entity.id;
        entity.id = {next_id++};
        entity.returns = 0;
        entity.place = {};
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
    if (!column.payload) return;
    const auto& data = *column.payload;
    for (const auto& [at, be] : data.block_entities) level.block_entities.emplace_back(at, *be);
    for (const auto& entity : data.entities) level.entities.push_back(*entity);
    for (std::size_t i = 0; i < data.ticks.size(); ++i)
        for (const auto& tick : data.ticks[i]) level.ticks.push_back({static_cast<TickList>(i), tick});
    level.turn_offs.insert(level.turn_offs.end(), data.turn_offs.begin(), data.turn_offs.end());
}

const Section* ColumnStore::section_of(const Sections& own, bool generated, std::int32_t y) const {
    if (const auto* section = own.find(y)) return section;
    return generated ? flat_.find(y) : nullptr;
}

// Walks the columns of one chunk X together, so that the cells come out by
// X, Y and Z and a large world needs no sort.
void ColumnStore::append_blocks(LevelDump& level) const {
    std::vector<std::pair<ChunkPos, const Column*>> order;
    order.reserve(columns_.size());
    for (const auto& [pos, column] : columns_) order.emplace_back(pos, &column);
    std::ranges::sort(order, {}, [](const auto& entry) { return entry.first; });
    std::size_t count = level.blocks.size();
    for (const auto& [pos, column] : order) {
        for (const auto& entry : column->blocks.entries) count += entry.section.block_count();
        if (column->generated)
            for (const auto& entry : flat_.entries)
                if (!column->blocks.find(entry.y)) count += entry.section.block_count();
    }
    level.blocks.reserve(count);
    // Per section height, the origin Z and cells of each occupied section.
    std::vector<std::vector<std::pair<std::int32_t, gameplay::SectionView>>> layers(shape_.sections());
    for (auto first = order.begin(); first != order.end();) {
        const auto x = first->first.x;
        const auto last = std::find_if(first, order.end(), [x](const auto& entry) { return entry.first.x != x; });
        for (int i = 0; i < shape_.sections(); ++i) {
            layers[i].clear();
            for (auto it = first; it != last; ++it)
                if (const auto* s = section_of(it->second->blocks, it->second->generated, (shape_.min_y >> 4) + i))
                    if (const auto view = s->view(); view.bits) layers[i].emplace_back(it->first.z * 16, view);
        }
        for (int dx = 0; dx < 16; ++dx)
            for (int i = 0; i < shape_.sections(); ++i)
                for (int dy = 0; dy < 16; ++dy)
                    for (const auto& [z, cells] : layers[i])
                        for (int dz = 0; dz < 16; ++dz) {
                            const auto state = cells.at(contracts::section_local_index({dx, dy, dz}));
                            if (state != gameplay::blocks::air())
                                level.blocks.emplace_back(BlockPos{x * 16 + dx, shape_.min_y + i * 16 + dy, z + dz}, state.raw());
                        }
        first = last;
    }
}

// One column of the same walk.
void ColumnStore::append_blocks(ChunkPos pos, decltype(LevelDump::blocks)& out) const {
    const auto it = columns_.find(pos);
    if (it == columns_.end()) return;
    std::vector<gameplay::SectionView> layers(shape_.sections());
    std::size_t count = out.size();
    for (int i = 0; i < shape_.sections(); ++i)
        if (const auto* s = section_of(it->second.blocks, it->second.generated, (shape_.min_y >> 4) + i)) {
            layers[i] = s->view();
            count += s->block_count();
        }
    out.reserve(count);
    for (int dx = 0; dx < 16; ++dx)
        for (int i = 0; i < shape_.sections(); ++i) {
            if (!layers[i].bits) continue;
            for (int dy = 0; dy < 16; ++dy)
                for (int dz = 0; dz < 16; ++dz) {
                    const auto state = layers[i].at(contracts::section_local_index({dx, dy, dz}));
                    if (state != gameplay::blocks::air())
                        out.emplace_back(BlockPos{pos.x * 16 + dx, shape_.min_y + i * 16 + dy, pos.z * 16 + dz}, state.raw());
                }
        }
}

void ColumnStore::append_to(LevelDump& level, Tick now) const {
    append_blocks(level);
    append_records(level, now);
}

std::shared_ptr<const PackedColumns> ColumnStore::snapshot(LevelDump& level, Tick now) const {
    append_records(level, now);
    return std::make_shared<const PackedColumns>(*this);
}

// Keep the same column walk as dump(), but no pointers into the live
// store. Even the last release of a snapshot cannot affect a live write.
PackedColumns::PackedColumns(const ColumnStore& live) : store_(live.shape_) {
    const auto copy = [](const ColumnStore::Sections& from, ColumnStore::Sections& to) {
        to.entries.reserve(from.entries.size());
        for (const auto& [y, section] : from.entries) to.entries.push_back({y, section.clone()});
    };
    copy(live.flat_, store_.flat_);
    store_.columns_.reserve(live.columns_.size());
    for (const auto& [pos, column] : live.columns_) {
        auto& saved = store_.columns_[pos];
        saved.generated = column.generated;
        copy(column.blocks, saved.blocks);
    }
}

void PackedColumns::append(ChunkPos pos, decltype(LevelDump::blocks)& out) const { store_.append_blocks(pos, out); }

void PackedColumns::expand(LevelDump& level) const { store_.append_blocks(level); }

void ColumnStore::append_records(LevelDump& level, Tick now) const {
    level.pending_structures = pending_structures_;
    level.chunks.reserve(level.chunks.size() + columns_.size());
    for (const auto& [pos, entries] : awaiting_) append_column(level, pos, now);
    for (const auto& [pos, column] : columns_) append_column(level, pos, now);
}

namespace {
constexpr auto by_pos = [](const auto& entry) { return entry.first; };

// Bring one sorted list of an image up to date with the column. Reports
// out(old, now) for each difference, null where one side has no such key.
// Unchanged elements stay where they are.
template <class T, class Live, class Key, class LiveKey, class Same, class Make, class Out>
void reconcile(std::vector<T>& image, std::span<const Live> live, Key key, LiveKey live_key, Same same, Make make, Out out) {
    if (std::ranges::equal(image, live, {}, key, live_key)) {
        for (std::size_t i = 0; i < image.size(); ++i) {
            if (same(image[i], live[i])) continue;
            auto next = make(live[i]);
            out(&image[i], &next);
            image[i] = std::move(next);
        }
        return;
    }
    std::vector<T> result;
    result.reserve(live.size());
    std::size_t i = 0;
    for (const auto& entry : live) {
        for (; i < image.size() && key(image[i]) < live_key(entry); ++i) out(&image[i], static_cast<const T*>(nullptr));
        const bool both = i < image.size() && key(image[i]) == live_key(entry);
        if (both && same(image[i], entry)) {
            result.push_back(std::move(image[i++]));
            continue;
        }
        result.push_back(make(entry));
        out(both ? &image[i++] : nullptr, &result.back());
    }
    for (; i < image.size(); ++i) out(&image[i], static_cast<const T*>(nullptr));
    image = std::move(result);
}

using LiveBlockEntity = std::pair<BlockPos, const gameplay::BlockEntity*>;

std::vector<LiveBlockEntity> sorted_block_entities(const ColumnStore::Payload* data) {
    std::vector<LiveBlockEntity> out;
    if (!data) return out;
    out.reserve(data->block_entities.size());
    for (const auto& [pos, be] : data->block_entities) out.emplace_back(pos, be.get());
    std::ranges::sort(out, {}, by_pos);
    return out;
}

std::vector<const gameplay::Entity*> sorted_entities(const ColumnStore::Entities* entities) {
    std::vector<const gameplay::Entity*> out;
    if (entities)
        for (const auto& e : *entities) out.push_back(e.get());
    std::ranges::sort(out, {}, &gameplay::Entity::id);
    return out;
}

// Heap order and the order of torch turn-offs are immaterial to a save.
// Only sort when a permutation could keep the column clean. The audit
// still needs the live order in the image, even for a dirty column.
template <class T, class Less>
void reconcile_order(std::vector<T>& image, const std::vector<T>& live, Less less, bool& dirty) {
    if (image == live) return;
    if (image.size() != live.size()) dirty = true;
    if (!dirty) {
        auto sorted = live;
        std::ranges::sort(sorted, less);
        std::ranges::sort(image, less);
        dirty = image != sorted;
    }
    image = live;
}
} // namespace

void ColumnStore::track(Tick now, bool audit) {
    tracked_ = true;
    audit_ = audit;
    const auto step = [&](const Entities& entities) {
        for (const auto& e : entities) remember_step(*e, now);
    };
    for (const auto& [pos, entities] : awaiting_) {
        if (!entities.empty()) images_.emplace(pos, image_of(pos, now));
        step(entities);
    }
    for (const auto& [pos, column] : columns_) {
        if (audit_ || column.record.level != ChunkLevel::unloaded) images_.emplace(pos, image_of(pos, now));
        if (column.payload) step(column.payload->entities);
    }
}

ColumnStore::Image ColumnStore::image_of(ChunkPos pos, Tick now) const {
    Image image;
    const Payload* data = nullptr;
    const Entities* entities = nullptr;
    if (const auto it = columns_.find(pos); it != columns_.end()) {
        image.exists = true;
        image.record = it->second.record;
        if (image.record.resumes <= now) image.record.resumes = 0;
        image.blocks = it->second.blocks;
        image.generated = it->second.generated;
        if ((data = it->second.payload.get())) entities = &data->entities;
    } else if (const auto waiting = awaiting_.find(pos); waiting != awaiting_.end()) {
        entities = &waiting->second;
    }
    for (const auto& [at, be] : sorted_block_entities(data)) image.block_entities.emplace_back(at, *be);
    for (const auto* e : sorted_entities(entities)) image.entities.push_back(*e);
    if (data) {
        image.ticks = data->ticks;
        image.turn_offs = data->turn_offs;
    }
    return image;
}

// An unloaded column drops its image when the tick closes. Take it again
// before the first change; the column is still as last published.
void ColumnStore::remember(ChunkPos pos) {
    const auto* column = find_column(pos);
    if (!column || column->record.level != ChunkLevel::unloaded) return;
    if (!audit_) images_.try_emplace(pos, image_of(pos, 0));
    else require_marked(pos, 0);
}

void ColumnStore::require_marked(ChunkPos pos, Tick now) const {
    static const Image none;
    const auto it = images_.find(pos);
    const auto& said = it == images_.end() ? none : it->second;
    const auto live = image_of(pos, now);
    const auto sections = [](const Entry& a, const Entry& b) { return a.y == b.y && a.section.same_blocks(b.section); };
    if (said.exists != live.exists || said.record != live.record || said.generated != live.generated ||
        !std::ranges::equal(said.blocks.entries, live.blocks.entries, sections) ||
        said.block_entities != live.block_entities || !std::ranges::equal(said.entities, live.entities, same_entity) ||
        said.ticks != live.ticks || said.turn_offs != live.turn_offs)
        throw std::logic_error(std::format("strict: missed dirty mark on column [{},{}]", pos.x, pos.z));
}

void ColumnStore::publish(Tick now, Published& out) {
    stepped_.clear();
    starts_.clear();
    pending_changed_ = pending_before_ && *pending_before_ != pending_structures_;
    pending_before_.reset();
    auto& feed = out.feed;
    const auto block_entities = feed.block_entities.size(),
               entities = feed.entities.size(), chunks = feed.chunks.size(), dirty = out.dirty.columns.size();
    for (const auto pos : inhabited_) {
        if (modified_.contains(pos)) continue;
        images_.at(pos).record.inhabited_time = columns_.at(pos).record.inhabited_time;
        out.dirty.columns.push_back({dimension_, pos});
        ++out.work.columns;
    }
    inhabited_.clear();
    if (audit_) {
        // The images already have the new ages, so every untouched column
        // must equal its image, also the ones near players.
        for (const auto& [pos, column] : columns_)
            if (!modified_.contains(pos)) require_marked(pos, now);
        for (const auto& [pos, entities] : awaiting_)
            if (!modified_.contains(pos)) require_marked(pos, now);
    }
    for (const auto pos : modified_) compare(pos, now, out);
    modified_.clear();
    report_edits(feed);

    // The touched columns come in no order. Each list names a thing once,
    // also an entity that moved from one column to another.
    const auto order = [](auto& list, std::size_t from, auto key) {
        std::ranges::sort(list.begin() + static_cast<std::ptrdiff_t>(from), list.end(), {}, key);
    };
    order(feed.block_entities, block_entities, std::identity{});
    order(feed.entities, entities, std::identity{});
    feed.entities.erase(std::unique(feed.entities.begin() + static_cast<std::ptrdiff_t>(entities), feed.entities.end()),
                        feed.entities.end());
    order(feed.chunks, chunks, std::identity{});
    order(out.dirty.columns, dirty, std::identity{});
}

// Newly loaded columns change millions of cells. Take the sections of one
// chunk X together and walk their rows by X, Y and Z instead of sorting.
void ColumnStore::report_edits(ChangeFeed& feed) {
    std::ranges::sort(edits_, {}, [](const Edit& e) { return std::tuple{e.pos.x, e.y, e.pos.z}; });
    std::size_t count = feed.blocks.size();
    for (const auto& e : edits_)
        for (const auto row : e.rows) count += static_cast<std::size_t>(std::popcount(row));
    feed.blocks.reserve(count);
    for (auto group = edits_.begin(); group != edits_.end();) {
        const auto end = std::find_if_not(group, edits_.end(), [x = group->pos.x](const Edit& e) { return e.pos.x == x; });
        for (int x = 0; x < 16; ++x)
            for (auto layer = group; layer != end;) {
                const auto next = std::find_if_not(layer, end, [y = layer->y](const Edit& e) { return e.y == y; });
                for (int y = 0; y < 16; ++y)
                    for (auto e = layer; e != next; ++e)
                        for (auto row = e->rows[x << 4 | y]; row; row &= row - 1) {
                            const int z = std::countr_zero(row);
                            feed.blocks.push_back({dimension_, {e->pos.x * 16 + x, e->y * 16 + y, e->pos.z * 16 + z},
                                                   e->cells.view().at(contracts::section_local_index({x, y, z}))});
                        }
                layer = next;
            }
        group = end;
    }
    edits_.clear();
}

void ColumnStore::compare(ChunkPos pos, Tick now, Published& out) {
    visit(pos);
    ++out.work.columns;
    auto& image = images_[pos];
    const auto* column = find_column(pos);
    const auto* data = column ? column->payload.get() : nullptr;
    const auto* waiting = data ? &data->entities : nullptr;
    if (!column)
        if (const auto at = awaiting_.find(pos); at != awaiting_.end()) waiting = &at->second;
    bool dirty = false, visible = false; // visible to the readers of the start

    Start start{image.record, {}, image.generated, {}};
    bool replace_sections = false;
    for (const auto& [at, be] : image.block_entities)
        if (be.kind == gameplay::BlockType::moving_piston) start.pistons.emplace_back(at, be.motion);

    if (column) {
        auto record = column->record;
        if (record.resumes <= now) record.resumes = 0;
        // Age alone is saved, but nothing that reads the start of the tick
        // or the feed depends on it.
        if (image.exists && record.inhabited_time != image.record.inhabited_time) {
            image.record.inhabited_time = record.inhabited_time;
            dirty = true;
        }
        if (!image.exists || record != image.record) {
            out.feed.chunks.emplace_back(dimension_, pos);
            image.exists = visible = dirty = true;
            image.record = std::move(record);
        }
        const auto unchanged = [](const Entry& a, const Entry& b) { return a.y == b.y && a.section.shares(b.section); };
        if (image.generated != column->generated ||
            !std::ranges::equal(image.blocks.entries, column->blocks.entries, unchanged)) {
            static const Section air;
            for (auto y = shape_.min_y >> 4; y < (shape_.min_y + shape_.height) >> 4; ++y) {
                const auto* old = section_of(image.blocks, image.generated, y);
                const auto* next = section_of(column->blocks, column->generated, y);
                if (!old) old = &air;
                if (!next) next = &air;
                if (next->shares(*old)) continue;
                out.work.blocks += 4096;
                Edit edit{pos, y, *next};
                bool changed = false;
                next->diff(*old, [&](std::uint32_t i) {
                    edit.rows[(i & 15) << 4 | i >> 8] |= static_cast<std::uint16_t>(1u << ((i >> 4) & 15));
                    changed = true;
                });
                if (!changed) continue;
                visible = dirty = true;
                edits_.push_back(std::move(edit));
            }
            replace_sections = true;
        }
    }

    const auto live_blocks = sorted_block_entities(data);
    out.work.records += std::max(live_blocks.size(), image.block_entities.size());
    using Placed = std::pair<BlockPos, gameplay::BlockEntity>;
    reconcile(image.block_entities, std::span(live_blocks), by_pos, by_pos,
        [](const Placed& a, const LiveBlockEntity& b) { return a.second == *b.second; },
        // Borrow until reconcile assigns into the image. A hopper clock
        // change can reuse the existing slot vector on every tick.
        [](const LiveBlockEntity& b) -> std::pair<BlockPos, const gameplay::BlockEntity&> { return {b.first, *b.second}; },
        [&](const Placed* old, const auto* next) {
            out.feed.block_entities.emplace_back(dimension_, next ? next->first : old->first);
            dirty = true;
            if ((old && old->second.kind == gameplay::BlockType::moving_piston) ||
                (next && next->second.kind == gameplay::BlockType::moving_piston)) visible = true;
            if (old) out.gone.add(old->second);
            if (next) out.found.add(next->second);
        });

    const auto live = sorted_entities(waiting);
    out.work.records += std::max(live.size(), image.entities.size());
    for (const auto* e : live) remember_step(*e, now);
    reconcile(image.entities, std::span(live), std::mem_fn(&gameplay::Entity::id), std::mem_fn(&gameplay::Entity::id),
        [](const gameplay::Entity& a, const gameplay::Entity* b) { return same_entity(a, *b); },
        [](const gameplay::Entity* b) { return *b; },
        [&](const gameplay::Entity* old, const gameplay::Entity* next) {
            dirty = true;
            // The feed compares numbers and a checkpoint compares bits.
            if (!old || !next || *old != *next) out.feed.entities.emplace_back(dimension_, (next ? next : old)->id);
            if (old) out.gone.add(*old);
            if (next) out.found.add(*next);
        });

    static const Payload none;
    const auto& rest = data ? *data : none;
    for (std::size_t i = 0; i < rest.ticks.size(); ++i) {
        out.work.records += std::max(rest.ticks[i].size(), image.ticks[i].size());
        reconcile_order(image.ticks[i], rest.ticks[i], gameplay::tick_before, dirty);
    }
    reconcile_order(image.turn_offs, rest.turn_offs, std::ranges::less{}, dirty);

    if (dirty) out.dirty.columns.push_back({dimension_, pos});
    // Most timer and inventory changes need no separate start-of-tick
    // sections. Keep the previous ones only after checking the pistons too.
    if (visible) {
        start.blocks = image.blocks;
        starts_.emplace(pos, std::move(start));
    }
    if (replace_sections) {
        image.blocks = column->blocks;
        image.generated = column->generated;
    }
    if (column ? !audit_ && column->record.level == ChunkLevel::unloaded : image.entities.empty()) images_.erase(pos);
}

std::optional<contracts::Generation> ColumnStore::start_generation(ChunkPos pos) const {
    const LevelDump::Chunk* record = nullptr;
    if (const auto start = starts_.find(pos); start != starts_.end()) record = &start->second.record;
    else if (const auto image = images_.find(pos); image != images_.end()) record = &image->second.record;
    if (!record || record->level == ChunkLevel::unloaded) return std::nullopt;
    return contracts::Generation{record->generation};
}

std::optional<std::uint8_t> ColumnStore::start_piston(BlockPos pos) const {
    const auto chunk = contracts::chunk_of(pos);
    if (const auto start = starts_.find(chunk); start != starts_.end()) {
        const auto& pistons = start->second.pistons;
        const auto it = std::ranges::lower_bound(pistons, pos, {}, by_pos);
        if (it != pistons.end() && it->first == pos) return it->second;
        return std::nullopt;
    }
    const auto find = [&](const auto& entries, auto value) -> std::optional<std::uint8_t> {
        for (const auto& entry : entries)
            if (entry.first == pos && value(entry).kind == gameplay::BlockType::moving_piston) return value(entry).motion;
        return std::nullopt;
    };
    if (const auto image = images_.find(chunk); image != images_.end())
        return find(image->second.block_entities, [](const auto& entry) -> const auto& { return entry.second; });
    // An untouched unloaded column is still as it was.
    if (const auto it = columns_.find(chunk); it != columns_.end() && it->second.payload)
        return find(it->second.payload->block_entities, [](const auto& entry) -> const auto& { return *entry.second; });
    return std::nullopt;
}

std::vector<ChunkPos> ColumnStore::start_columns() const {
    std::vector<ChunkPos> out;
    for (const auto& [pos, image] : images_)
        if (start_generation(pos)) out.push_back(pos);
    for (const auto& [pos, start] : starts_)
        if (!images_.contains(pos) && start_generation(pos)) out.push_back(pos);
    return out;
}

void ColumnStore::share(ChunkPos pos, const ColumnStore& live, const Sections& own, bool generated) {
    auto& column = columns_[pos];
    column.record = {.pos = pos, .level = ChunkLevel::entity_ticking, .load = 31, .simulation = 31};
    column.blocks = own;
    // This store has no template, so take the generated sections as well.
    if (generated)
        for (const auto& entry : live.flat_.entries)
            if (!own.find(entry.y)) *column.blocks.find_or_create(entry.y, true) = entry.section;
}

void ColumnStore::share_start(ChunkPos pos, const ColumnStore& live) {
    if (const auto start = live.starts_.find(pos); start != live.starts_.end())
        share(pos, live, start->second.blocks, start->second.generated);
    else if (const auto image = live.images_.find(pos); image != live.images_.end())
        share(pos, live, image->second.blocks, image->second.generated);
    else share(pos, live, {}, false);
}

void ColumnStore::share(ChunkPos pos, const ColumnStore& live) {
    const auto& column = live.columns_.at(pos);
    share(pos, live, column.blocks, column.generated);
}

} // namespace circuit::runtime::detail
