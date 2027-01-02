// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "density_graph.hpp"
#include <array>
#include <bit>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

// Evaluates a density graph along vertical lines and by demand. A line holds
// the samples of every step that somebody asked for, at one X and Z and a fixed
// distance in Y. A step computes missing samples only, and it asks an operand
// only for the samples it reads: one side of a choice, two ordinates of a
// spline, the second side of a minimum where the first does not decide.
namespace circuit::server::density {

// Samples of one line, by their index from the bottom.
class Mask {
public:
    static constexpr int capacity = 384;
    [[nodiscard]] static Mask range(int from, int to) noexcept;
    void set(int i) noexcept { words_[static_cast<unsigned>(i) / 64] |= std::uint64_t{1} << (i % 64); }
    [[nodiscard]] bool test(int i) const noexcept { return words_[static_cast<unsigned>(i) / 64] >> (i % 64) & 1; }
    [[nodiscard]] bool any() const noexcept;
    [[nodiscard]] Mask without(const Mask& other) const noexcept;
    Mask& operator|=(const Mask& other) noexcept;
    // Call f(first, last) for each group of adjacent samples.
    template<class F> void runs(F&& f) const {
        for (int at = next(0, 0); at < capacity;) {
            const int end = next(at, ~std::uint64_t{});
            f(at, end);
            at = next(end, 0);
        }
    }

private:
    std::array<std::uint64_t, capacity / 64> words_{};
    // The first set sample from `at` on, or the first clear one.
    [[nodiscard]] int next(int at, std::uint64_t flip) const noexcept {
        if (at >= capacity) return capacity;
        auto word = static_cast<unsigned>(at) / 64;
        auto bits = (words_[word] ^ flip) & (~std::uint64_t{} << (at % 64));
        while (!bits) {
            if (++word == words_.size()) return capacity;
            bits = words_[word] ^ flip;
        }
        return static_cast<int>(word) * 64 + std::countr_zero(bits);
    }
};

struct Row {
    Mask done;
    double* values{};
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

class Line {
public:
    // What a step means that refers to other lines: the sheet of a flat cache
    // and the corners of a noise cell read their argument themselves.
    enum class Kind { tile, point, block };

    Line(Field& field, Kind kind, int count, int stride);
    // Forget what depends on a changed coordinate.
    void move(int x, int y, int z);
    [[nodiscard]] const double* need(int step, const Mask& want);

private:
    Field& field_;
    Kind kind_;
    int count_, stride_;
    int x_{}, y_{}, z_{};
    bool placed_{};
    std::vector<Row*> rows_;
    std::vector<int> used_;

    void compute(const Step& step, double* out, const Mask& want);
    void select(const Step& step, double* out, const Mask& want, const double* value, Mask& rest, bool first) const;
    template<class Sample> void sample(const Mask& want, double* out, Sample&& sample) const;
    friend class Field;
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
    [[nodiscard]] Line block_line() { return {*this, Line::Kind::block, graph_.shape.height / stride_, stride_}; }
    // Share the distant islands of an area below 64 blocks.
    void share_islands() { islands_.emplace(); }

private:
    friend class Line;
    const Graph& graph_;
    const int stride_;
    const int tiles_, corners_;
    Arena<double, 16 * 1024> samples_;
    Arena<Row, 128> rows_;
    std::vector<Line> tile_lines_, corner_lines_;
    std::optional<IslandDensity::Window> islands_;
    // By interpolated field: samples at the stride of a block line along the
    // vertical edges of the cells, and along the faces across the current X.
    struct Edge {
        int x{}, z{};
        bool placed{};
        Row row;
    };
    std::vector<Edge> edges_, faces_;
    std::vector<double> rise_;

    [[nodiscard]] Row* row(int count);
    [[nodiscard]] double tile(int step, int x, int z);
    [[nodiscard]] double island(int x, int z);
    [[nodiscard]] const double* edge(int grid, int x, int z, const Mask& cells);
    [[nodiscard]] const double* face(int grid, int x, int z, const Mask& cells);
    void interpolate(int grid, int x, int z, const Mask& want, double* out);
};

} // namespace circuit::server::density
