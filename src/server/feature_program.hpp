// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "biome_source.hpp"
#include "feature_order.hpp"
#include "tile_cache.hpp"
#include <circuit/gameplay/decoration_random.hpp>
#include <circuit/gameplay/growth.hpp>
#include <circuit/gameplay/packed_column.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <circuit/gameplay/world_generator.hpp>
#include <array>
#include <bitset>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <set>
#include <string_view>
#include <vector>

namespace circuit::server::features {
using Json = auth::Json;
using Terrain = gameplay::Terrain;
using Block = gameplay::BlockState;
using Site = contracts::BlockPos;
using Chunk = contracts::ChunkPos;
using Slot = Terrain::MaterialId;
using StateMask = std::bitset<Terrain::material_limit>;
using Mask = std::bitset<256>;
using Schedule = std::array<FeatureSchedule, 11>;

// All draws come from the placement stream. The Gaussian cache belongs
// to that stream, never the global level RNG or a neighbouring source.
struct Stream {
    gameplay::RandomSequence source;
    std::optional<double> other{};
    // A feature grown in a live world draws from its level instead.
    gameplay::LevelRandom* level{};
    int below(int limit) {
        return level ? level->next_int(limit) : static_cast<int>(gameplay::decoration::draw(source, limit));
    }
    float unit() { return level ? level->next_float() : source.next_float(); }
    int difference(int radius) {
        const int first = below(radius + 1);
        return first - below(radius + 1);
    }
    Site offset(Site p, int xz, int y) {
        return {p.x + difference(xz), p.y + difference(y), p.z + difference(xz)};
    }
    double precise();
    double normal();
};

using Draw = std::function<int(Stream&)>;
[[nodiscard]] Draw provider(const Json&, int first, int last, int depth = 0);
// `placement`: the draws of that generator revision and later ones.
[[nodiscard]] Draw altitude(const Json&, contracts::WorldShape, bool placement, int depth = 0);

struct Material {
    Block block;
    std::uint32_t raw{};
    std::string_view name;
    bool air{}, water{}, lava{}, solid{}, leaves{}, replaceable{};
    std::uint32_t key{}; // of the block in the registry
    [[nodiscard]] bool fluid() const { return lava || water; }
};
struct Materials {
    std::vector<Material> slots;
    std::vector<Block> states;
    bool objects{};
    StateMask logs{};
    std::map<Slot, std::array<Slot, 8>> distance;
    Slot add(Block block, bool generated = false);
    Slot special(std::string_view release, std::string_view name,
                 std::span<const std::pair<std::string, std::string>> properties = {});
    Slot add(std::string_view release, std::string_view name,
             std::span<const std::pair<std::string, std::string>> properties = {});
    Slot add(std::string_view release, const Json& data);
    Slot alter(Slot value, std::string_view key, std::string_view property);
    [[nodiscard]] const Material& operator[](Slot id) const { return slots[id]; }
};

struct Program;
struct Change {
    int cell;
    Slot state;
    // 0 denotes a normal write, 1 a fluid update. Objects occupy
    // indices 2..4097. Structural foliage can replace a solid cell.
    // The last two leave an immediate fluid turn or a block turn.
    static constexpr std::uint16_t structural = UINT16_MAX, spring = UINT16_MAX - 1, turn = UINT16_MAX - 2;
    // Indices from here to `turn` name a guard of the program: the write
    // replaces only blocks that the guard accepts, also those that a
    // neighbouring source has put there.
    static constexpr std::uint16_t guarded = 4098;
    [[nodiscard]] bool guard() const { return detail >= guarded && detail < turn; }
    std::uint16_t detail{};
    [[nodiscard]] bool object() const { return detail >= 2 && detail < 4098; }
};
struct Edits {
    std::array<std::vector<Change>, 9> tiles;
    std::vector<std::shared_ptr<const gameplay::BlockEntity>> objects;
    std::vector<std::shared_ptr<const gameplay::Entity>> residents;
    auto& operator[](int index) { return tiles[index]; }
    const auto& operator[](int index) const { return tiles[index]; }
};
// The first two follow the current blocks. The generation maps (_WG) stay
// as they were before the first feature or structure of the world.
enum class Surface { world, ocean, motion, no_leaves, initial_world, initial_ocean };

// The first free heights above the undecorated terrain, which every pass asks
// for around every source: of any block and of the ocean floor, in Z,X order.
class InitialHeights {
public:
    struct Maps { std::array<std::int16_t, 256> world, ocean; };
    using Saved = std::shared_ptr<const Maps>;
    [[nodiscard]] static Saved survey(const gameplay::PackedColumn& column, const Materials& materials, int min_y);
    template<class Make>
    [[nodiscard]] Saved get(Chunk pos, Make&& make) const { return maps_.get(pos, std::forward<Make>(make)); }

private:
    TileCache<Saved, 64> maps_; // 4 MiB at most
};

// A feature sees the immutable substrate and its own source's earlier
// changes. Never use a living chunk, even when it happens to be loaded.
class Window {
    struct Tile {
        // The substrate, and the planes that somebody has read or written.
        std::shared_ptr<const gameplay::PackedColumn> ground;
        std::unique_ptr<Slot[]> cells;
        std::bitset<384> ready;
        int top{}; // planes up to the highest that can hold more than air
        gameplay::BiomeField::Cells biomes;
        std::optional<Mask> included;
        InitialHeights::Saved heights;
    };
    std::array<Tile, 9> tiles_{};
    Edits changes_{};
    static constexpr int allowance = 1 << 20;
    int remaining_{allowance};
    // A live world: cells come one by one from the caller.
    std::function<Slot(Site)> live_, live_biome_;
    std::map<std::array<int, 3>, Slot> touched_;
    Slot& slot(Site site);
    int tile(Chunk pos) const;
    int cell(Site site) const;
    Tile& column(Chunk pos, int index);
    Slot* plane(Tile& tile, int y);
    int surface(Tile& tile, int column, Surface kind);
public:
    const Program& plan;
    Chunk source;
    // Live growth needs every write in order across columns. A failed
    // attempt discards the list before the level can see it.
    std::vector<gameplay::GrownBlock>* growth{};
    Window(const Program& program, Chunk center) : plan(program), source(center) {}
    Window(const Program& program, Chunk center, Terrain::Cells initial);
    // `live` may extend the program's materials, whose storage must not move.
    Window(const Program& program, Chunk center, std::function<Slot(Site)> live, std::function<Slot(Site)> biome = {})
        : live_(std::move(live)), live_biome_(std::move(biome)), plan(program), source(center) {}
    void consume();
    [[nodiscard]] bool inside(Site site) const;
    [[nodiscard]] Slot get(Site site);
    [[nodiscard]] const Material& at(Site site);
    [[nodiscard]] int top(Site site, Surface surface);
    [[nodiscard]] Slot biome(Site site);
    [[nodiscard]] bool active(const Mask& mask);
    bool put(Site site, Slot slot, std::uint16_t detail = 0);
    bool stamp(Site site, Slot slot);
    // What another source has already written; no change of this one.
    void underlay(Site site, Slot changed) { slot(site) = changed; }
    bool install(Site site, Slot slot, gameplay::BlockEntity value);
    void resident(gameplay::Entity actor);
    Edits finish() { return std::move(changes_); }
    // A feature starts with a full allowance. Undo what it has done since
    // when it cannot finish.
    struct Mark {
        std::array<std::size_t, 9> changes{};
        std::size_t objects{}, residents{};
    };
    [[nodiscard]] Mark begin();
    void undo(const Mark&);
};

using Predicate = std::function<bool(Window&, Site)>;
using Action = std::function<bool(Window&, Site, Stream&)>;
struct State {
    std::function<Slot(Stream&, Site)> sample;
    StateMask values;
    Slot operator()(Stream& stream, Site pos) const { return sample(stream, pos); }
};

struct Entry {
    unsigned step{}, index{};
    Mask active;
    Action action;
    std::string name{};
};

struct Program {
    std::string release;
    std::uint64_t seed{};
    std::array<std::uint64_t, 2> factors{};
    contracts::WorldShape shape{};
    contracts::WorldShape generated{}; // the blocks that the noise fills; height anchors count from its ends
    Terrain::Handle ground;
    Terrain::Handle initial; // undecorated; `ground` stands in without it
    std::shared_ptr<const InitialHeights> initial_heights; // of `initial`, shared by the passes of a level
    Materials materials;
    BiomeMap biomes;
    std::int64_t hash{};
    std::vector<Entry> placements;
    std::vector<std::string> loot_tables;
    std::vector<std::function<bool(const Materials&, Slot)>> guards; // see Change::guarded
    unsigned expanded{};
    bool turns{}, wooded_ground{}, residents{};
    bool official{}; // see GeneratorRevision
    std::set<std::string_view> yields; // the blocks trees grow over, by the tag of the data packs
    // A source proposal is independent of the clock. Resolve time-sensitive
    // traits only on the owning column's first installation of a copy.
    void (*at_birth)(gameplay::Entity&, std::int64_t day_time){};
};

// Names of blocks. Most questions are about the block of a material.
class Names {
public:
    Names() = default;
    Names(std::initializer_list<std::string_view> names) : Names(names.begin(), names.end()) {}
    template<class Iterator> Names(Iterator first, Iterator last) { for (; first != last; ++first) insert(*first); }
    void insert(std::string_view name);
    [[nodiscard]] bool contains(const Material& material) const noexcept {
        return material.key < blocks_.size() && blocks_[material.key];
    }
    [[nodiscard]] bool contains(std::string_view name) const { return names_.contains(name); }
    [[nodiscard]] auto begin() const { return names_.begin(); }
    [[nodiscard]] auto end() const { return names_.end(); }

private:
    std::set<std::string_view> names_;
    std::vector<bool> blocks_; // by the index of the registry
};

[[nodiscard]] Site position(const Json&, int limit);
[[nodiscard]] contracts::Direction direction(std::string_view value);
[[nodiscard]] bool survives(Window&, Site, std::string_view name);

struct Compiler {
    const contracts::VersionBundle& bundle;
    const data::DataPacks& packs;
    Program& plan;
    [[nodiscard]] Slot block(std::string_view name) const { return plan.materials.add(plan.release, name); }
    [[nodiscard]] Slot state(const Json& node) const { return plan.materials.add(plan.release, node); }
    [[nodiscard]] Names names(const Json&, bool tag = false) const;
    [[nodiscard]] Predicate predicate(const Json& node, int depth = 0) const;
    [[nodiscard]] State palette(const Json& node, int depth = 0) const;
    [[nodiscard]] Action modifiers(const Json& list, const Mask& eligible, Action next) const;
    [[nodiscard]] Action woodland(std::string_view, const Json&, const Mask&, int) const;
    [[nodiscard]] Action forest(std::string_view, const Json&, const Mask&, int) const;
    [[nodiscard]] Action aquatic(std::string_view, const Json&) const;
    [[nodiscard]] Action groves(std::string_view, const Json&) const;
    [[nodiscard]] Action fungi(std::string_view, const Json&) const;
    [[nodiscard]] Action nether(std::string_view, const Json&) const;
    [[nodiscard]] Action sites(std::string_view, const Json&) const;
    [[nodiscard]] Action dripstone(std::string_view, const Json&) const;
    [[nodiscard]] Action caves(std::string_view, const Json&) const;
    [[nodiscard]] Action multiface(std::string_view, const Json&) const;
    [[nodiscard]] Action geode(std::string_view, const Json&) const;
    [[nodiscard]] Action rooms(std::string_view, const Json&) const;
    [[nodiscard]] Action fossils(std::string_view, const Json&) const;
    [[nodiscard]] Action icebergs(std::string_view, const Json&) const;
    [[nodiscard]] Action sculk(std::string_view, const Json&) const;
    [[nodiscard]] Action reefs(std::string_view, const Json&) const;
    [[nodiscard]] Action minerals(std::string_view, const Json&) const;
    [[nodiscard]] Action surfaces(std::string_view, const Json&) const;
    [[nodiscard]] Action configured(const Json& node, const Mask& eligible, int depth) const;
    [[nodiscard]] Action placed(const Json& node, const Mask& eligible, int depth = 0) const;
    [[nodiscard]] Json resource(std::string_view type, const std::string& name) const;
};

// Structure decoration can mix template writes and placed features in
// the same bounded window. Compile after the previous stage's palette
// is known. Resolve every reference before installing the pass.
[[nodiscard]] Program prepare_features(const contracts::VersionBundle&, const Terrain::Handle& ground,
                                       const BiomeMap&, std::uint64_t seed);
// A configured feature for live growth, such as a sapling's tree. Throws
// std::invalid_argument when the packs lack it or Circuit cannot place it.
[[nodiscard]] gameplay::Growth compile_growth(const contracts::VersionBundle&, const data::DataPacks&,
                                              const std::string& id);
// The same for any configured feature and all that it leaves. `shape` holds
// the blocks that the generator of the level fills.
using LiveFeature = std::function<gameplay::WorldGenerator::Result(
    Site, const gameplay::GenerationWindow&, gameplay::LevelRandom&)>;
[[nodiscard]] LiveFeature compile_live_feature(const contracts::VersionBundle&, const data::DataPacks&, const std::string& id,
                                               contracts::WorldShape shape, contracts::WorldShape generated, const BiomeMap&);
[[nodiscard]] Terrain::Handle apply_features(const contracts::VersionBundle&, Terrain::Handle, Program);
// What the passes of one generator, in all its levels, remember of their output.
[[nodiscard]] std::shared_ptr<gameplay::CachePool> proposal_pool();

// `cached` is `source`, the undecorated terrain, with a column cache.
struct Undecorated {
    Terrain::Handle source, cached;
    std::shared_ptr<const InitialHeights> heights;
};
[[nodiscard]] Undecorated undecorated(Terrain::Handle);
[[nodiscard]] Terrain::Handle decorate(const contracts::VersionBundle&, const data::DataPacks&, Terrain::Handle ground,
                                      const Undecorated&, const BiomeMap&, const Schedule&, unsigned first, unsigned last,
                                      std::uint64_t seed, contracts::WorldShape generated);

} // namespace circuit::server::features
