// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "density_graph.hpp"
#include "level_mask.hpp"
#include "tile_cache.hpp"
#include <memory>
#include <optional>
#include <span>
#include <vector>

// Evaluates a density graph along vertical lines and by demand. A line holds
// the samples of every step that somebody asked for, at one X and Z and a fixed
// distance in Y. A step computes missing samples only, and it asks an operand
// only for the samples it reads: one side of a choice, two ordinates of a
// spline, one side of a minimum. What decides that is first taken from bounds,
// which cost no noise: a field that grows with the depth under the ground soon
// leaves the range in which a noise of known strength can matter.
namespace circuit::server::density {

using Mask = LevelMask;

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
            blocks_.push_back(std::make_unique_for_overwrite<T[]>(block));
            left_ = block;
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
// a corner takes 2 KiB, and the whole store 4 MiB.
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
    enum class Kind { tile, point, block, cell };

    // A block line takes its bounds from the line of the cells it stands in.
    Line(Field& field, Kind kind, int count, int stride, Line* cells = nullptr);
    // Forget what depends on a changed coordinate.
    void move(int x, int y, int z);
    // The values of a step, valid at the wanted samples.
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
    int count_, stride_;
    Line* cells_;
    int shift_{}; // from a sample to its bounds
    int x_{}, y_{}, z_{};
    bool placed_{};
    std::vector<Row*> rows_;
    std::vector<Limits*> limits_;
    std::vector<int> used_, limited_;
    Seams::Saved adopted_;

    // The samples of the line with the bounds that stand for these, and back.
    [[nodiscard]] Mask coarse(const Mask& samples) const;
    [[nodiscard]] Mask fine(const Mask& samples, const Mask& within) const;
    void compute(const Step& step, double* out, const Mask& want);
    void limit(const Step& step, const Limits& out, const Mask& want);
    void extreme(const Step& step, double* out, const Mask& want);
    template<class Sample> void sample(const Mask& want, double* out, Sample&& sample) const;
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
    [[nodiscard]] Line block_line(Line& cells) {
        return {*this, Line::Kind::block, graph_.shape.height / stride_, stride_, &cells};
    }
    [[nodiscard]] Line cell_line() { return {*this, Line::Kind::cell, graph_.shape.height / graph_.height, graph_.height}; }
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
    Arena<Row, 128> rows_;
    Arena<Limits, 128> limits_;
    std::vector<Line> tile_lines_, corner_lines_;
    std::optional<IslandDensity::Window> islands_;
    Precision precision_{};
    const Seams* seams_{};
    // By interpolated field: samples at the stride of a block line along the
    // vertical edges of the cells, and along their north and south faces at
    // each X within a cell.
    struct Edge {
        int x{}, z{};
        bool placed{};
        Row row;
    };
    std::vector<Edge> edges_, faces_;
    std::vector<double> rise_;
    std::vector<Bounds> ranges_;

    [[nodiscard]] Row* row(int count);
    // What is known of a step before it is evaluated, the same for each sample.
    [[nodiscard]] Bounds range(int step);
    [[nodiscard]] double tile(int step, int x, int z);
    [[nodiscard]] double island(int x, int z);
    [[nodiscard]] const double* edge(int grid, int x, int z, const Mask& cells);
    [[nodiscard]] const double* face(int grid, int x, int z, const Mask& cells);
    void interpolate(int grid, int x, int z, const Mask& want, double* out);
    // The bounds of an interpolated field in the cells at a corner.
    void enclose(int grid, int x, int z, const Mask& cells, double* low, double* high);
    [[nodiscard]] Line& corner(int x, int z);
};

} // namespace circuit::server::density
