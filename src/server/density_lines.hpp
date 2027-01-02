// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "density_graph.hpp"
#include "level_mask.hpp"
#include "tile_cache.hpp"
#include <algorithm>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

// Evaluates a density graph along vertical lines and by demand. A line holds
// the samples of every step that somebody asked for, at one X and Z and a fixed
// distance in Y, or for the boxes of blocks of the noise cells there. A step
// computes missing samples only, and it asks an operand only for the samples it
// reads: one side of a choice, two ordinates of a spline, one side of a
// minimum. What decides that is first taken from bounds,
// which cost no noise: a field that grows with the depth under the ground soon
// leaves the range in which a noise of known strength can matter.
namespace circuit::server::density {

// A column has at most 97 corners of noise cells. Longer lines go in parts.
using Mask = BasicLevelMask<128>;

struct Row {
    Mask done;
    double* values{};
};

// How much noise the bounds of a cell may cost.
enum class Precision {
    estimates, // the octaves of the terrain noise with the most weight
    corners    // every interpolated field that still matters
};

struct Limits {
    Mask done;
    Precision precision{};
    double *low{}, *high{};
};

// Rows and samples live as long as the evaluation that owns them.
template<class T, std::size_t block>
class Arena {
public:
    [[nodiscard]] T* take(int count) {
        const auto size = static_cast<std::size_t>(count);
        if (size > left_) {
            // A row of the largest noise cells is longer than a usual block.
            left_ = std::max(block, size);
            blocks_.push_back(std::make_unique_for_overwrite<T[]>(left_));
        }
        left_ -= size;
        return blocks_.back().get() + left_;
    }

private:
    std::vector<std::unique_ptr<T[]>> blocks_;
    std::size_t left_{};
};

class Field;

// The interpolated fields at the corners of noise cells that lie on the border
// of a chunk. Up to four columns read each of them, so an evaluation starts with
// what the ones before it found there. At 384 blocks of height and five fields
// a corner takes 2 KiB, and the store of a graph 4 MiB with cells 4 blocks wide.
// The most that a pack can ask for, 16 fields in cells 16 wide and 4 high, makes
// it 54 MiB for each graph.
class Seams {
public:
    struct Corner {
        std::vector<Mask> done; // by interpolated field
        std::vector<double> values;
    };
    using Saved = std::shared_ptr<const Corner>;
    [[nodiscard]] Saved find(contracts::ChunkPos corner) const { return corners_.find(corner).value_or(nullptr); }
    void keep(contracts::ChunkPos corner, Saved values) const { corners_.keep(corner, std::move(values)); }

private:
    TileCache<Saved, 64> corners_;
};

// An interval for each sample of a line.
struct Bounds {
    const double *low{}, *high{};
};

class Line {
public:
    // What a step means that refers to other lines: the sheet of a flat cache
    // and the corners of a noise cell read their argument themselves. A sample
    // of a cell line stands for all blocks of one noise cell. It has bounds only.
    // A box line has an entry for all blocks of a noise cell at once, by Y, then
    // Z, then X, since most work is the same for them.
    // A sample of a layer line stands for all blocks of a column between two
    // heights, and one of a hull line for all corners of its noise cells there.
    // These have bounds only, too, and no noise along Y makes them closer.
    enum class Kind { tile, point, corner, cell, box, layer, hull };

    // `cells` has the bounds for the entries of a box line, or those for the
    // corners around a layer line.
    Line(Field& field, Kind kind, int count, int stride, Line* cells = nullptr);
    // Forget what depends on a changed coordinate.
    void move(int x, int y, int z);
    // The values of a step, valid at the wanted entries.
    [[nodiscard]] const double* need(int step, const Mask& want);
    // Intervals around the values, without evaluating a noise along Y.
    [[nodiscard]] Bounds bounds(int step, const Mask& want);
    // Exchange the values of the interpolated fields with other evaluations.
    void adopt(Seams::Saved corner);
    [[nodiscard]] Seams::Saved publish() const;
    [[nodiscard]] std::optional<contracts::ChunkPos> place() const {
        return placed_ ? std::optional(contracts::ChunkPos{x_, z_}) : std::nullopt;
    }

private:
    Field& field_;
    Kind kind_;
    int count_, stride_; // of the entries
    Line* judge_;
    int above_{}; // how many entries of `judge_` lie below the first one here
    // The samples of an entry: of its box along X or Z, along Y, and in all.
    int side_{1}, rise_{1}, unit_{1};
    int x_{}, y_{}, z_{};
    bool placed_{};
    // What exists by step, and the steps of these. The field owns the tables,
    // and a line that nobody moves to a place has none.
    Row** rows_{};
    Limits** limits_{};
    int *used_{}, *limited_{};
    int uses_{}, limitations_{};
    Seams::Saved adopted_;

    // The bounds from `judge_` for the entries of this line.
    [[nodiscard]] Bounds judged(int step, const Mask& want);
    void compute(const Step& step, double* out, const Mask& want);
    void limit(const Step& step, const Limits& out, const Mask& want);
    void extreme(const Step& step, double* out, const Mask& want);
    void choose(const Step& step, double* out, const Mask& want);
    void bend(const Step& step, double* out, const Mask& want);
    // Call f(i) for the samples of the entries, or f(i, entry).
    template<class F> void each(const Mask& want, F&& f) const;
    // The entries with a sample for which f(i, entry) is true.
    template<class F> [[nodiscard]] Mask any(const Mask& want, F&& f) const;
    void copy(const double* from, double* out, const Mask& want) const;
    template<class F> void leaf(const Step& step, const Mask& want, double* out, F&& f) const;
};

// The lines of one evaluation. Tiles and corners are found by their position;
// a line that stands elsewhere moves. Nothing here outlives its owner, and the
// graph never changes.
class Field {
public:
    // `extent` blocks on each side can be asked without moving a line back.
    Field(const Graph& graph, int extent, int stride);
    Field(const Field&) = delete;
    Field& operator=(const Field&) = delete;

    [[nodiscard]] const Graph& graph() const noexcept { return graph_; }
    // The values of whole boxes take much room: a line has only a few of them,
    // and moves along Y from one group to the next.
    static constexpr int group = 8;
    [[nodiscard]] Line box_line(Line& cells) {
        return {*this, Line::Kind::box, std::min(group, graph_.shape.height / graph_.height), graph_.height, &cells};
    }
    [[nodiscard]] Line cell_line() { return {*this, Line::Kind::cell, graph_.shape.height / graph_.height, graph_.height}; }
    // For a column of `deep` blocks at a time. Both stand at its first corner.
    [[nodiscard]] Line hull_line(int deep) { return {*this, Line::Kind::hull, graph_.shape.height / deep, deep}; }
    [[nodiscard]] Line layer_line(Line& hull, int deep) { return {*this, Line::Kind::layer, graph_.shape.height / deep, deep, &hull}; }
    // Ask for bounds again after this: what is known by now makes them closer.
    void sharpen(Precision precision) noexcept { precision_ = precision; }
    // Use the corners that other columns left there, and leave the new ones.
    void share_corners(const Seams& seams) { seams_ = &seams; }
    void leave_corners() const;
    // Share the distant islands of an area below 64 blocks.
    void share_islands() { islands_.emplace(); }

private:
    friend class Line;
    const Graph& graph_;
    const int stride_;
    const int tiles_, corners_;
    Arena<double, 16 * 1024> samples_;
    Arena<Row*, 4096> row_tables_;
    Arena<Limits*, 4096> limit_tables_;
    Arena<int, 4096> lists_;
    Arena<Row, 128> rows_;
    Arena<Limits, 128> limits_;
    // A corner line has the values along Y, and goes on to another row of cells
    // when its own two are done. What is the same at every height stays in a
    // foot line for each corner.
    std::vector<Line> tile_lines_, foot_lines_, corner_lines_;
    std::optional<IslandDensity::Window> islands_;
    Precision precision_{};
    const Seams* seams_{};
    std::vector<double> rise_, across_; // the weights of the blocks in a noise cell
    std::vector<Bounds> ranges_;

    [[nodiscard]] Row* row(int count);
    // What is known of a step before it is evaluated, the same for each sample.
    [[nodiscard]] Bounds range(int step);
    [[nodiscard]] double tile(int step, int x, int z);
    [[nodiscard]] double island(int x, int z);
    // The cells from `base` on, in boxes.
    void interpolate(int grid, int x, int z, const Mask& cells, int base, double* out);
    // The bounds of an interpolated field in the cells at a corner.
    void enclose(int grid, int x, int z, const Mask& cells, double* low, double* high);
    // The least and the greatest value at the corners of a column, for a step
    // that does not follow Y.
    [[nodiscard]] std::pair<double, double> hull(int step, int x, int z);
    [[nodiscard]] Line& corner(int x, int z);
    [[nodiscard]] Line& foot(int x, int z);
    void leave(const Line& corner) const;
};

} // namespace circuit::server::density
