// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/growth.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::gameplay {

// What a generator may read of a live level. The caller answers from the
// state of the current tick. `block` and `biome` are asked only in columns
// that `loaded` accepts and inside the build height; biome names are borrowed
// for the duration of the call.
struct GenerationWindow {
    std::function<bool(contracts::ChunkPos)> loaded;
    std::function<BlockState(contracts::BlockPos)> block;
    std::function<std::string_view(contracts::BlockPos)> biome;
    std::int64_t day_time{};
    bool growing_tree{}; // Growth from a plant, as distinct from /place feature.
};

// A block or fluid that asks for a scheduled turn, `delay` ticks from now.
// Without a delay it waits as long as after an ordinary update of its cell.
struct GeneratedTurn {
    contracts::BlockPos pos;
    std::optional<std::int32_t> delay{};
    bool fluid{};
    bool operator==(const GeneratedTurn&) const = default;
};

// What a generation leaves behind. Nothing is written by the generator: the
// caller applies the result in the order of the vectors and decides about
// updates, ids and packets. Every cell occurs once with its last state and
// contents, grouped by column. Residents have neither id nor UUID.
struct GeneratedPlacement {
    std::vector<GrownBlock> blocks;
    std::vector<GeneratedTurn> turns;
    std::vector<std::shared_ptr<const Entity>> residents;
};

enum class GenerationFailure : std::uint8_t {
    unknown,     // the data packs have no such entry
    unloaded,    // the placement reaches a column that is not loaded
    refused,     // it ran and placed nothing, such as a tree without room
    unsupported, // the entry exists, but Circuit cannot place it in a live level
};
struct GenerationError {
    GenerationFailure reason{};
    std::string message; // for a log, not for a client
};

struct JigsawRequest {
    std::string pool;   // start pool
    std::string target; // name of the jigsaw block that is put one block below `pos`
    std::int32_t depth{}; // levels after the start piece; without any the request is refused
    // The position of /place jigsaw. The generate button of a jigsaw block
    // passes the neighbour in front of the block.
    contracts::BlockPos pos;
    bool keep_jigsaws{};
};

// Places entries of the world generator in a live level: commands, saplings
// and jigsaw blocks. The answer depends only on the arguments, the answers of
// the window and the immutable data packs and seed of the world, so a replay
// that records the inputs repeats it. Both engines receive the same object
// through EngineOptions; RuleContext::generator() hands it to the rules.
//
// `random` is the random state of the level, which a feature draws from; draws
// made before a failure remain made. The layout of a structure or a jigsaw
// follows from the seed and the column alone. The official servers also draw
// from the level for the features inside their pieces; Circuit does not yet.
class WorldGenerator {
public:
    using Handle = std::shared_ptr<const WorldGenerator>;
    using Result = std::expected<GeneratedPlacement, GenerationError>;
    virtual ~WorldGenerator() = default;

    // One configured feature, without its placement rules.
    [[nodiscard]] virtual Result feature(contracts::DimensionId, std::string_view id, contracts::BlockPos,
                                         const GenerationWindow&, LevelRandom& random) const = 0;
    [[nodiscard]] virtual Result jigsaw(contracts::DimensionId, const JigsawRequest&, const GenerationWindow&,
                                        LevelRandom& random) const = 0;
    // One structure started in the column of the position, in any biome.
    [[nodiscard]] virtual Result structure(contracts::DimensionId, std::string_view id, contracts::BlockPos,
                                           const GenerationWindow&, LevelRandom& random) const = 0;

    // Whether the data packs have the entry, for the argument of a command.
    enum class Kind : std::uint8_t { feature, pool, structure };
    [[nodiscard]] virtual bool contains(Kind, std::string_view id) const = 0;
};

} // namespace circuit::gameplay
