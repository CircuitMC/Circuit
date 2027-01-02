// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/packed_column.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <algorithm>
#include <array>
#include <functional>
#include <span>
#include <stdexcept>
#include <utility>

namespace circuit::gameplay {
namespace {
using contracts::ChunkPos;
using Cells = Terrain::Cells;

// A pressure boundary can discharge once before ordinary scheduled
// fluid ticks begin. Use the geometry of the unpopulated neighbourhood.
// Only original sources participate, so new water cannot recursively
// advance another tick while a neighbouring column is being rebuilt.
class Discharge {
    static constexpr int rim = 7, width = 16 + 2 * rim, plane = width * width;
    static constexpr std::array<int, 4> sides{-width, width, -1, 1};
    const Cells& input_;
    Cells& changes_;
    const Terrain::MaterialId water_, falling_, flow_;
    const int base_, cell_;
    std::vector<int> order_;

    Terrain::MaterialId get(int index) const {
        return changes_[index] ? changes_[index] : input_[index];
    }
    bool wet(int i) const {
        const auto v = get(i);
        return v == water_ || v == falling_ || v == flow_;
    }
    bool open(int i) const {
        const auto v = get(i);
        return !v || v == falling_ || v == flow_;
    }
    bool hole(int i) const { return !get(i - plane) || wet(i - plane); }
    int neighbours(int i) const {
        int n = 0;
        for (int d : sides) n += get(i + d) == water_;
        return n;
    }

    int distance(int i, int from, int depth) const {
        int best = 1000;
        for (int side : sides) {
            if (side == from || !open(i + side)) continue;
            if (hole(i + side)) return depth;
            if (depth < 4) best = std::min(best, distance(i + side, -side, depth + 1));
        }
        return best;
    }

    Terrain::MaterialId liquid(int i) const {
        if (neighbours(i) >= 2 && (!hole(i) || get(i - plane) == water_)) return water_;
        return wet(i + plane) ? falling_ : flow_;
    }
    void place(int i, Terrain::MaterialId state) {
        changes_[i] = state;
        order_.push_back(i);
    }
    void spread(int i) {
        if (!get(i - plane)) {
            place(i - plane, liquid(i - plane));
            if (neighbours(i) < 3) return;
        }
        int best = 1000;
        std::array<Terrain::MaterialId, 4> next{};
        for (int n = 0; n < 4; ++n) {
            const int side = sides[n], j = i + side;
            if (!open(j)) continue;
            const int score = hole(j) ? 0 : distance(j, -side, 1);
            if (score > best) continue;
            if (score < best) next.fill(0);
            best = score;
            if (!get(j)) next[n] = liquid(j);
        }
        for (int n = 0; n < 4; ++n)
            if (next[n]) place(i + sides[n], next[n]);
    }

public:
    Discharge(const Cells& input, Cells& changes, Terrain::MaterialId water, Terrain::MaterialId falling,
              Terrain::MaterialId flow, int base, int cell)
        : input_(input), changes_(changes), water_(water), falling_(falling), flow_(flow),
          base_(base), cell_(cell) {}

    static constexpr int margin = rim, span = width;

    // Look for sources at the levels from `low` to below `high`.
    template<class Eligible>
    void apply(Eligible eligible, int low, int high) {
        // Include sources two cells beyond each edge. One can discharge
        // across the seam and the other can wake a boundary source.
        // The remaining five cells cover the side step and slope search.
        struct Source { int x, y, z, i; };
        std::vector<Source> sources;
        for (int y = low; y < high; ++y)
            for (int z = -2; z < 18; ++z) {
                int i = (y - base_) * plane + (z + rim) * width + rim - 2;
                for (int x = -2; x < 18; ++x, ++i) {
                    if (input_[i] != water_) continue;
                    if (get(i - plane) && std::ranges::none_of(sides, [&](int d) { return !get(i + d); })) continue;
                    if (eligible(x, y, z)) sources.push_back({x, y, z, i});
                }
            }
        // Pick a fixed order for bordering columns. Within one column
        // use the noise cells and scan each section from its top.
        const auto key = [this](const Source& s) {
            return std::array{s.x >> 4, s.z >> 4, s.y >> 4, (s.x & 15) / cell_, (s.z & 15) / cell_, -s.y, s.x, s.z};
        };
        std::ranges::sort(sources, {}, key);
        for (const auto& s : sources) spread(s.i);
    }

    template<class Notify>
    void notify(Notify emit) const {
        if (order_.empty()) return;
        // A cell is scheduled once, at the first change that touches it.
        // A cold load will use the recorded queue instead.
        for (const int i : order_) {
            emit(i);
            for (int d : {-1, 1, -plane, plane, -width, width}) emit(i + d);
        }
    }
};

// Postprocessing reads an immutable neighbourhood.
class Contacts {
    Terrain::Handle ground_;
    Terrain::ContactField field_;
    const int min_y_, height_;
    const Terrain::MaterialId water_, lava_, falling_, cooled_, flow_;
    const int cell_;

    enum : std::uint8_t { has_water = 1, has_lava = 2 };

    // What fluid sources lie in the planes of a column.
    void look(const PackedColumn& column, std::span<std::uint8_t> levels) const {
        std::array<Terrain::MaterialId, PackedColumn::plane> cells;
        for (int y = 0; y < std::min(height_, column.top()); ++y) {
            const auto level = static_cast<std::size_t>(y);
            const auto kind = [&](Terrain::MaterialId m) { return m == water_ ? has_water : m == lava_ ? has_lava : 0; };
            unsigned found{};
            if (column.uniform(level)) found = static_cast<unsigned>(kind(column.at(level * cells.size())));
            else {
                column.copy_plane(level, cells.data());
                for (const auto m : cells) found |= (m == water_) * unsigned{has_water} | (m == lava_) * unsigned{has_lava};
            }
            levels[level] |= static_cast<std::uint8_t>(found);
        }
    }

public:
    Contacts(Terrain::Handle ground, Terrain::ContactField field, contracts::WorldShape shape,
             Terrain::MaterialId water, Terrain::MaterialId lava, Terrain::MaterialId falling, Terrain::MaterialId cooled,
             Terrain::MaterialId flow, int cell)
        : ground_(std::move(ground)), field_(std::move(field)), min_y_(shape.min_y), height_(shape.height),
          water_(water), lava_(lava), falling_(falling), cooled_(cooled), flow_(flow), cell_(cell) {}

    Cells column(ChunkPos pos, Terrain::FluidUpdates* pending) const {
        const auto original = ground_->packed(pos);
        std::vector<std::uint8_t> levels(static_cast<std::size_t>(height_));
        look(*original, levels);
        if (!flow_ && std::ranges::none_of(levels, std::identity{})) return original->unpack();
        constexpr int rim = Discharge::margin, width = Discharge::span, plane = width * width;
        constexpr std::array<int, 4> sides{-width, -1, 1, width};
        const auto origin = contracts::chunk_origin(pos, min_y_);
        std::array<std::shared_ptr<const PackedColumn>, 9> around;
        for (int i = 0; i < 9; ++i) {
            const ChunkPos source{pos.x + i % 3 - 1, pos.z + i / 3 - 1};
            if (!contracts::within_border(contracts::chunk_origin(source))) continue;
            around[static_cast<std::size_t>(i)] = i == 4 ? original : ground_->packed(source);
            if (i != 4) look(*around[static_cast<std::size_t>(i)], levels);
        }
        unsigned kinds{};
        int low = height_, high = 0;
        for (int y = 0; y < height_; ++y)
            if (const auto found = levels[static_cast<std::size_t>(y)]) {
                kinds |= found;
                low = std::min(low, y);
                high = y + 1;
            }
        if (!(kinds & has_water) || (!flow_ && !(kinds & has_lava))) return original->unpack();
        // A source changes cells at its level and the one below, and looks one
        // level further down and up. The window begins at the level `base`, and
        // levels outside the world stay empty.
        const int base = std::max(low - 4, -1), top = std::min(high + 3, height_ + 1);
        Cells input(static_cast<std::size_t>((top - base) * plane));
        std::array<Terrain::ContactProbe, 9> probes;
        const auto at = [base](int x, int y, int z) { return (y - base) * plane + (z + rim) * width + x + rim; };
        // Normalize only the working window. An untouched cave-air
        // voxel must keep its original block state in the saved column.
        const auto palette = ground_->palette();
        const auto cave = static_cast<std::size_t>(std::ranges::find(palette, blocks::cave_air()) - palette.begin());
        std::array<Terrain::MaterialId, PackedColumn::plane> cells;
        for (int i = 0; i < 9; ++i) {
            const auto& source = around[static_cast<std::size_t>(i)];
            if (!source) continue;
            const int dx = i % 3 - 1, dz = i / 3 - 1;
            const int first = std::max(-rim, dx * 16), n = dx == 0 ? 16 : rim;
            for (int y = std::max(base, 0); y < std::min(top, height_); ++y) {
                source->copy_plane(static_cast<std::size_t>(y), cells.data());
                if (cave < palette.size()) std::ranges::replace(cells, static_cast<Terrain::MaterialId>(cave), Terrain::MaterialId{});
                for (int z = std::max(-rim, dz * 16); z < std::min(16 + rim, (dz + 1) * 16); ++z)
                    std::copy_n(cells.data() + (z & 15) * 16 + (first & 15), n, input.data() + at(first, y, z));
            }
        }
        Cells changes(input.size());
        const auto active = [&](int x, int y, int z) {
            const contracts::BlockPos p{origin.x + x, min_y_ + y, origin.z + z};
            const auto c = contracts::chunk_of(p);
            auto& probe = probes[(c.z - pos.z + 1) * 3 + (c.x - pos.x + 1)];
            if (!probe) probe = field_(c);
            return probe(p);
        };
        // Falling water and the first cooled face are resolved from the
        // same pre-contact cells. A source at a pressure boundary spills
        // into the lava. The interior of a pool cools on contact instead.
        const auto holds = [&](int y, unsigned kind) { return (levels[static_cast<std::size_t>(y)] & kind) != 0; };
        for (int y = std::max(low, 1); y < high; ++y)
            if (holds(y, has_water) && holds(y - 1, has_lava)) for (int z = -rim; z < 16 + rim; ++z)
                for (int x = -rim; x < 16 + rim; ++x) {
                    const auto i = at(x, y, z);
                    if (input[i] != water_ || input[i - plane] != lava_) continue;
                    changes[i - plane] = active(x, y, z) ? falling_ : cooled_;
                }
        auto wet = [&](int i) { return input[i] == water_ || changes[i] == falling_; };
        for (int y = low; y < high; ++y)
            if (holds(y, has_lava)) for (int z = -1; z <= 16; ++z)
                for (int x = -1; x <= 16; ++x) {
                    const auto i = at(x, y, z);
                    if (input[i] != lava_ || changes[i]) continue;
                    if (wet(i + plane) || std::ranges::any_of(sides, [&](int side) { return wet(i + side); }))
                        changes[i] = cooled_;
                }
        Discharge discharge(input, changes, water_, falling_, flow_, base, cell_);
        if (flow_) discharge.apply(active, std::max(low, 1), high);
        Cells output = original->unpack();
        std::vector<bool> queued;
        if (pending && flow_) {
            queued.resize(output.size());
            discharge.notify([&](int i) {
                const int y = i / plane + base, z = (i % plane) / width - rim, x = i % width - rim;
                if (y < 0 || y >= height_ || x < 0 || x >= 16 || z < 0 || z >= 16) return;
                const int local = y * 256 + z * 16 + x;
                if (queued[local]) return;
                const auto m = changes[i] ? changes[i] : input[i];
                if (m != water_ && m != flow_ && m != falling_ && m != lava_) return;
                const auto state = m == flow_ ? blocks::water_flowing(1) :
                                   m == falling_ ? blocks::water_falling() : ground_->palette()[m];
                pending->push_back({{origin.x + x, min_y_ + y, origin.z + z}, state});
                queued[local] = true;
            });
        }
        for (int y = std::max(base, 0); y < std::min(top, height_); ++y) {
            const auto level = std::span<const Terrain::MaterialId>(changes).subspan(static_cast<std::size_t>(at(-rim, y, -rim)), plane);
            if (!holds(y, has_water | has_lava) && std::ranges::none_of(level, std::identity{})) continue;
            for (int z = 0; z < 16; ++z)
                for (int x = 0; x < 16; ++x) {
                    const auto i = at(x, y, z);
                    const auto material = input[i];
                    const int cell = y * 256 + z * 16 + x;
                    if (changes[i]) output[cell] = changes[i];
                    if (material != lava_ && material != water_) continue;
                    if (!pending || changes[i] == cooled_ || (!queued.empty() && queued[cell])) continue;
                    if (!changes[i] && !changes[i - plane] && !changes[i + plane] &&
                        !std::ranges::any_of(sides, [&](int side) { return changes[i + side] != 0; })) continue;
                    const auto state = changes[i] ? blocks::water_falling() : ground_->palette()[material];
                    pending->push_back({{origin.x + x, min_y_ + y, origin.z + z}, state});
                }
        }
        return output;
    }
};
} // namespace

std::expected<Terrain::Handle, std::string> Terrain::with_fluid_contacts(Handle ground, ContactField field, int cell_width) {
    if (cell_width < 0 || cell_width > 16 || cell_width % 4) return std::unexpected("invalid discharge cell width");
    if (!ground || !field || ground->contacts_ || ground->structures_) return std::unexpected("invalid aquifer contact field");
    const auto& palette = ground->palette_;
    const auto water = std::ranges::find(palette, blocks::water_source());
    const auto lava = std::ranges::find(palette, lava_source());
    if (water == palette.end() || lava == palette.end()) return ground;
    std::shared_ptr<Terrain> result(new Terrain(*ground));
    result->cache_.reset(); // the contact pass changes both cells and initial fluid updates
    const auto slot = [&](BlockState state) -> Terrain::MaterialId {
        auto& colors = result->palette_;
        const auto old = std::ranges::find(colors, state);
        if (old != colors.end()) return static_cast<Terrain::MaterialId>(old - colors.begin());
        if (colors.size() >= material_limit) return 0;
        colors.push_back(state);
        return static_cast<Terrain::MaterialId>(colors.size() - 1);
    };
    const auto falling = slot(blocks::water_falling());
    const auto obsidian = slot(blocks::obsidian());
    const auto flow = cell_width ? slot(blocks::water_flowing(1)) : Terrain::MaterialId{};
    if (!falling || !obsidian || (cell_width && !flow)) return std::unexpected("aquifer contacts exceed the terrain palette");
    result->unchanged_ = {};
    // Nine columns read each of them.
    auto contacts = std::make_shared<Contacts>(cache_columns(ground, 8 * 1024 * 1024), std::move(field), ground->shape_,
        static_cast<Terrain::MaterialId>(water - palette.begin()), static_cast<Terrain::MaterialId>(lava - palette.begin()),
        falling, obsidian, flow, cell_width);
    result->sample_ = {};
    result->contacts_ = [contacts](ChunkPos pos, FluidUpdates* pending) { return contacts->column(pos, pending); };
    return result;
}

} // namespace circuit::gameplay
