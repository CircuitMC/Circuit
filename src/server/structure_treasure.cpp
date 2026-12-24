// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_treasure.hpp"
#include "generation_guard.hpp"
#include "structure_json.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/decoration_random.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <bit>
#include <mutex>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using gameplay::Terrain;
using gameplay::BlockState;
using Material = Terrain::MaterialId;
using structure_json::bad;
namespace registry = gameplay::registry;

struct Cell {
    bool open{}, blocks{}, backing{}, opaque{}, object{};
};
Cell cell(BlockState value) {
    const auto raw = gameplay::physics::registry_state_of(value);
    const auto key = raw ? registry::block_of(*raw) : std::nullopt;
    if (!key) bad("invalid burial material");
    const auto name = registry::game_name(*key);
    const bool open = value.is_air() || name == "water" || name == "lava";
    const bool backing = name == "stone" || name == "granite" || name == "andesite" ||
                         name == "diorite" || name == "sandstone";
    return {open, registry::solid(*raw), backing, registry::block(*key).opaque,
            !registry::block_entity_type(*raw).empty()};
}

struct Patch {
    BlockPos at{};
    std::int64_t seed{};
    std::array<std::pair<BlockPos, Material>, 6> writes{};
    std::size_t size{};
    void put(BlockPos pos, Material material) {
        writes.at(size++) = {pos, material};
    }
};

class Burials {
    const Terrain::Handle base_;
    const TreasureDraw draw_;
    const std::uint64_t seed_;
    const std::array<std::uint64_t, 2> factors_;
    std::vector<Cell> cells_;
    Material sand_{};
    std::array<Material, 6> chests_{};
    struct Entry {
        std::optional<ChunkPos> pos;
        Patch patch;
    };
    mutable std::mutex mutex_;
    mutable std::array<Entry, 64> rows_{};

    Patch plan(ChunkPos pos, const Terrain::Cells* existing) const {
        const auto index = draw_(pos);
        if (!index) return {};
        Terrain::Cells owned;
        if (!existing) {
            owned = base_->column(pos);
            existing = &owned;
        }
        const auto& shape = base_->shape();
        const auto lookup = [&](BlockPos p) {
            return existing->at((p.y - shape.min_y) * 256 + (p.z & 15) * 16 + (p.x & 15));
        };
        auto at = chunk_origin(pos, shape.min_y + shape.height);
        at.x += 9;
        at.z += 9;
        // The placement height can differ from the eligibility height.
        // Search the painted terrain after previous decorations.
        while (at.y > shape.min_y && !cells_.at(lookup(at.relative(Direction::down))).blocks) --at.y;
        while (at.y > shape.min_y && !cells_.at(lookup(at.relative(Direction::down))).backing) --at.y;
        if (at.y == shape.min_y) return {};
        if (!shape.contains_y(at.y) || !shape.contains_y(at.y + 1))
            bad("buried treasure reaches the build ceiling");
        const auto original = lookup(at);
        if (cells_.at(original).object) bad("buried treasure would replace a block entity");
        const auto cap = cells_[original].open ? sand_ : original;
        const auto support = lookup(at.relative(Direction::down));
        Patch patch{};
        std::array<bool, 6> opaque{};
        for (auto face : all_directions) {
            if (face == Direction::down) continue;
            const auto side = at.relative(face);
            auto state = lookup(side);
            if (cells_.at(state).open) {
                const bool hollow = face != Direction::up && cells_.at(lookup(side.relative(Direction::down))).open;
                state = hollow ? support : cap;
                patch.put(side, state);
            }
            opaque[std::to_underlying(face)] = cells_[state].opaque;
        }
        Direction facing = Direction::north;
        int walls{};
        for (auto d : horizontal_directions) if (opaque[std::to_underlying(d)]) {
            facing = opposite(d);
            ++walls;
        }
        if (walls != 1) {
            for (auto d : {Direction::north, Direction::south, Direction::west, Direction::east}) {
                facing = d;
                if (!opaque[std::to_underlying(d)]) break;
            }
        }
        patch.put(at, chests_[std::to_underlying(facing)]);
        patch.at = at;
        auto rng = gameplay::decoration::stream(seed_, factors_, pos.x, pos.z, 3, *index);
        patch.seed = std::bit_cast<std::int64_t>(gameplay::decoration::long_word(rng));
        if (!patch.seed) bad("a zero chest seed cannot be represented as deferred loot");
        return patch;
    }

public:
    Burials(Terrain::Handle ground, TreasureDraw draw, std::uint64_t seed, std::string_view release,
            std::vector<BlockState>& palette)
        : base_(std::move(ground)), draw_(std::move(draw)), seed_(seed), factors_(gameplay::decoration::weights(seed)) {
        const auto add = [&](BlockState value) {
            const auto found = std::ranges::find(palette, value);
            if (found != palette.end()) return static_cast<Material>(found - palette.begin());
            if (palette.size() >= Terrain::material_limit) bad("treasure material budget");
            palette.push_back(value);
            return static_cast<Material>(palette.size() - 1);
        };
        const auto sand = registry::find_block(release, "minecraft:sand");
        if (!sand) bad("missing sand");
        const auto raw = registry::block(*sand).default_state;
        sand_ = add(gameplay::physics::modeled_state_of(raw).value_or(BlockState::registered(raw)));
        for (auto d : horizontal_directions)
            chests_[std::to_underlying(d)] = add(gameplay::blocks::chest(d));
        for (const auto& value : palette) cells_.push_back(cell(value));
    }

    Patch at(ChunkPos pos, const Terrain::Cells* given = nullptr) const {
        auto& slot = rows_[(pos.x & 7) + 8 * (pos.z & 7)];
        {
            const std::lock_guard lock(mutex_);
            if (slot.pos == pos) return slot.patch;
        }
        auto patch = plan(pos, given);
        const std::lock_guard lock(mutex_);
        slot = {pos, patch};
        return patch;
    }
};
} // namespace

BuriedTerrain bury(const VersionBundle& version, std::uint64_t seed, Terrain::Handle ground, TreasureDraw draw) {
    if (!ground || !ground->matches(version, seed) || !draw) bad("invalid treasure source");
    std::vector<BlockState> palette(ground->palette().begin(), ground->palette().end());
    const auto pass = std::make_shared<const Burials>(ground, std::move(draw), seed,
                                                       version.schema.content_release, palette);
    const auto sample = [ground, pass](ChunkPos pos) {
        auto cells = ground->column(pos);
        const auto patch = pass->at(pos, &cells);
        for (std::size_t i = 0; i < patch.size; ++i) {
            const auto [p, id] = patch.writes[i];
            cells.at((p.y - ground->shape().min_y) * 256 + (p.z & 15) * 16 + (p.x & 15)) = id;
        }
        return cells;
    };
    const auto objects = [pass](ChunkPos pos, Terrain::BlockEntities& boxes) {
        const auto patch = pass->at(pos);
        if (!patch.size) return;
        for (std::size_t i = 0; i < patch.size; ++i) boxes.erase(patch.writes[i].first);
        gameplay::BlockEntity box{};
        box.kind = gameplay::BlockType::chest;
        box.slots.resize(27);
        box.loot = {gameplay::DeferredLoot::Table::named, patch.seed, "minecraft:chests/buried_treasure"};
        boxes.emplace(patch.at, std::move(box));
    };
    auto result = guarded_features(version, std::move(ground), std::move(palette), sample, {}, objects);
    return {std::move(result), [pass](ChunkPos pos) {
        const auto patch = pass->at(pos);
        return patch.size ? patch.at.y : treasure_marker_y;
    }};
}
} // namespace circuit::server::jigsaw
