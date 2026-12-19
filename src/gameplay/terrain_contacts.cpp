// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/terrain.hpp>
#include <algorithm>
#include <array>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace circuit::gameplay {
namespace {
using contracts::ChunkPos;
using Cells = Terrain::Cells;

// Postprocessing reads an immutable neighbourhood. At most one cell
// outside the column can cool a cell inside it. One more is needed to
// identify the fluid jobs along that shared face.
class Contacts {
    struct Entry {
        std::mutex mutex;
        ChunkPos pos{};
        std::shared_ptr<const Cells> cells;
    };
    Terrain::Handle ground_;
    Terrain::ContactField field_;
    const int min_y_, height_;
    const std::uint8_t water_, lava_, falling_, cooled_;
    mutable std::array<Entry, 16> entries_{};

    std::shared_ptr<const Cells> raw(ChunkPos pos) const {
        auto& slot = entries_[(pos.z & 3) * 4 + (pos.x & 3)];
        {
            std::lock_guard lock(slot.mutex);
            if (slot.cells && slot.pos == pos) return slot.cells;
        }
        auto cells = std::make_shared<const Cells>(ground_->column(pos));
        std::lock_guard lock(slot.mutex);
        slot.pos = pos;
        slot.cells = cells;
        return cells;
    }

public:
    Contacts(Terrain::Handle ground, Terrain::ContactField field, contracts::WorldShape shape,
             std::uint8_t water, std::uint8_t lava, std::uint8_t falling, std::uint8_t cooled)
        : ground_(std::move(ground)), field_(std::move(field)), min_y_(shape.min_y), height_(shape.height),
          water_(water), lava_(lava), falling_(falling), cooled_(cooled) {}

    Cells column(ChunkPos pos, Terrain::FluidUpdates* pending) const {
        const auto original = raw(pos);
        if (std::ranges::none_of(*original, [&](auto m) { return m == water_ || m == lava_; })) return *original;
        constexpr int rim = 2, width = 16 + 2 * rim, plane = width * width;
        constexpr std::array<int, 4> sides{-width, -1, 1, width};
        const auto origin = contracts::chunk_origin(pos, min_y_);
        Cells input((height_ + 2) * plane);
        std::array<Terrain::ContactProbe, 9> probes;
        const auto at = [](int x, int y, int z) { return (y + 1) * plane + (z + rim) * width + x + rim; };
        for (int dz = -1; dz <= 1; ++dz) for (int dx = -1; dx <= 1; ++dx) {
            const ChunkPos source{pos.x + dx, pos.z + dz};
            if (!contracts::within_border(contracts::chunk_origin(source))) continue;
            const auto cells = (dx || dz) ? raw(source) : original;
            const int first = std::max(-rim, dx * 16);
            const int n = dx == 0 ? 16 : rim;
            for (int z = std::max(-rim, dz * 16); z < std::min(16 + rim, (dz + 1) * 16); ++z)
                for (int y = 0; y < height_; ++y)
                    std::copy_n(cells->data() + y * 256 + (z & 15) * 16 + (first & 15), n, input.data() + at(first, y, z));
        }
        if (std::ranges::find(input, water_) == input.end() || std::ranges::find(input, lava_) == input.end())
            return *original;
        Cells changes(input.size());
        // Falling water and the first cooled face are resolved from the
        // same pre-contact cells. A source at a pressure boundary spills
        // into the lava. The interior of a pool cools on contact instead.
        for (int y = 1; y < height_; ++y)
            for (int z = -rim; z < 16 + rim; ++z)
                for (int x = -rim; x < 16 + rim; ++x) {
                    const auto i = at(x, y, z);
                    if (input[i] != water_ || input[i - plane] != lava_) continue;
                    const contracts::BlockPos p{origin.x + x, min_y_ + y, origin.z + z};
                    const auto c = contracts::chunk_of(p);
                    auto& probe = probes[(c.z - pos.z + 1) * 3 + (c.x - pos.x + 1)];
                    if (!probe) probe = field_(c);
                    changes[i - plane] = probe(p) ? falling_ : cooled_;
                }
        auto wet = [&](int i) { return input[i] == water_ || changes[i] == falling_; };
        for (int y = 0; y < height_; ++y)
            for (int z = -1; z <= 16; ++z)
                for (int x = -1; x <= 16; ++x) {
                    const auto i = at(x, y, z);
                    if (input[i] != lava_ || changes[i]) continue;
                    if (wet(i + plane) || std::ranges::any_of(sides, [&](int side) { return wet(i + side); }))
                        changes[i] = cooled_;
                }
        Cells output = *original;
        for (int y = 0; y < height_; ++y)
            for (int z = 0; z < 16; ++z)
                for (int x = 0; x < 16; ++x) {
                    const auto i = at(x, y, z);
                    const auto material = input[i];
                    if (material != lava_ && material != water_) continue;
                    if (changes[i]) output[y * 256 + z * 16 + x] = changes[i];
                    if (!pending || changes[i] == cooled_) continue;
                    if (!changes[i] && !changes[i - plane] && !changes[i + plane] &&
                        !std::ranges::any_of(sides, [&](int side) { return changes[i + side] != 0; })) continue;
                    const auto state = changes[i] ? blocks::water_falling() : ground_->palette()[material];
                    pending->push_back({{origin.x + x, min_y_ + y, origin.z + z}, state});
                }
        return output;
    }
};
} // namespace

std::expected<Terrain::Handle, std::string> Terrain::with_fluid_contacts(Handle ground, ContactField field) {
    if (!ground || !field || ground->contacts_) return std::unexpected("invalid aquifer contact field");
    const auto& palette = ground->palette_;
    const auto water = std::ranges::find(palette, blocks::water_source());
    const auto lava = std::ranges::find(palette, lava_source());
    if (water == palette.end() || lava == palette.end()) return ground;
    std::shared_ptr<Terrain> result(new Terrain(*ground));
    const auto slot = [&](BlockState state) -> std::uint8_t {
        auto& colors = result->palette_;
        const auto old = std::ranges::find(colors, state);
        if (old != colors.end()) return static_cast<std::uint8_t>(old - colors.begin());
        if (colors.size() >= 256) return 0;
        colors.push_back(state);
        return static_cast<std::uint8_t>(colors.size() - 1);
    };
    const auto falling = slot(blocks::water_falling());
    const auto obsidian = slot(blocks::obsidian());
    if (!falling || !obsidian) return std::unexpected("aquifer contacts exceed the terrain palette");
    auto contacts = std::make_shared<Contacts>(ground, std::move(field), ground->shape_,
        static_cast<std::uint8_t>(water - palette.begin()), static_cast<std::uint8_t>(lava - palette.begin()), falling, obsidian);
    result->sample_ = {};
    result->contacts_ = [contacts](ChunkPos pos, FluidUpdates* pending) { return contacts->column(pos, pending); };
    return result;
}

} // namespace circuit::gameplay
