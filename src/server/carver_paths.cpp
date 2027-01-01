// SPDX-License-Identifier: AGPL-3.0-only
#include "carvers.hpp"
#include <circuit/gameplay/sky.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace circuit::server::carving {
using gameplay::LevelRandom;

float Scalar::sample(LevelRandom& random) const {
    if (shape == Shape::constant) return low;
    const auto width = high - low;
    if (shape == Shape::uniform) return low + random.next_float() * width;
    const auto side = (width - plateau) * .5f;
    const auto first = random.next_float() * (width - side);
    return low + first + random.next_float() * side;
}

int Height::sample(LevelRandom& random) const {
    if (constant) return low;
    const int width = high - low;
    if (plateau < 0 || plateau >= width) return low + random.next_int(width + 1);
    const int side = (width - plateau) / 2;
    const int first = random.next_int(width - side + 1);
    return low + first + random.next_int(side + 1);
}

namespace {
using gameplay::table_cos;
using gameplay::table_sin;
using Chunk = contracts::ChunkPos;
constexpr float pi = std::numbers::pi_v<float>;
constexpr int reach = 8;
constexpr int extent = (reach - 1) * 16;

struct Salt {
    std::uint64_t index{}, x{}, z{};

    explicit Salt(std::uint64_t value) : index(value) {
        LevelRandom source(std::bit_cast<std::int64_t>(value));
        x = static_cast<std::uint64_t>(source.next_long());
        z = static_cast<std::uint64_t>(source.next_long());
    }
    LevelRandom stream(Chunk pos) const {
        const auto a = static_cast<std::uint64_t>(pos.x) * x;
        const auto b = static_cast<std::uint64_t>(pos.z) * z;
        return LevelRandom(std::bit_cast<std::int64_t>(index ^ a ^ b));
    }
};

struct Point {
    double x, y, z;
};

struct Section {
    double floor;
    std::span<const float> widths{};

    bool contains(double horizontal, double vertical, int row) const {
        if (widths.empty()) return vertical > floor && horizontal + vertical * vertical < 1.;
        return horizontal * widths[row - 1] + vertical * vertical / 6. < 1.;
    }
};

// All writes go to a single destination. Paths that start elsewhere can
// be replayed from their own seeds without loading those columns or
// consulting the order in which the destination's neighbours were built.
class Window {
    const Program& world_;
    contracts::BlockPos start_;
    gameplay::Terrain::Cells& cells_;
    std::vector<std::uint64_t> mask_;
    std::function<AquiferCell(contracts::BlockPos)> cavity_;

    bool visit(int i) {
        auto& word = mask_[i / 64];
        const std::uint64_t bit = std::uint64_t{1} << (i % 64);
        if (word & bit) return false;
        word |= bit;
        return true;
    }
    std::optional<std::uint8_t> fill(const Config& c, int x, int y, int z) const {
        if (c.kind == Config::Kind::nether)
            return y < start_.y + 32 ? world_.lava : world_.cave_air;
        if (y <= c.lava) return world_.lava;
        if (!cavity_) {
            if (y >= world_.sea) return 0;
            return world_.lava_sea || y < -54 ? world_.lava : world_.water;
        }
        switch (cavity_({start_.x + x, y, start_.z + z})) {
        case AquiferCell::water: return world_.water;
        case AquiferCell::lava: return world_.lava;
        case AquiferCell::air: return 0;
        case AquiferCell::solid: return {};
        }
        return {};
    }

public:
    Window(const Program& world, Chunk pos, gameplay::Terrain::Cells& cells)
        : world_(world), start_(contracts::chunk_origin(pos, world.shape.min_y)), cells_(cells),
          mask_(static_cast<std::size_t>(world.shape.height) * 4) {
        if (world.aquifer) cavity_ = world.aquifer->cavity_probe(pos);
    }

    bool distant(Point p, int left, float width) const {
        const double dx = p.x - (start_.x + 8), dz = p.z - (start_.z + 8);
        const double span = width + 18.f;
        return dx * dx + dz * dz > left * left + span * span;
    }

    void cut(const Config& c, Point p, double radius, double height, const Section& section) {
        if (!(radius > 0. && height > 0.)) return;
        p.x -= start_.x;
        p.z -= start_.z;
        if (p.x + radius < 0. || p.z + radius < 0. || p.x - radius >= 16. || p.z - radius >= 16.) return;
        const auto down = [](double v) { return static_cast<int>(std::floor(v)); };
        const int x0 = std::max(0, down(p.x - radius) - 1), x1 = std::min(15, down(p.x + radius));
        const int z0 = std::max(0, down(p.z - radius) - 1), z1 = std::min(15, down(p.z + radius));
        const int y0 = std::max(start_.y + 1, down(p.y - height) - 1);
        const int y1 = std::min(start_.y + world_.shape.height - 8, down(p.y + height) + 1);
        for (int x = x0; x <= x1; ++x) {
            const double dx = (x + .5 - p.x) / radius;
            for (int z = z0; z <= z1; ++z) {
                const double dz = (z + .5 - p.z) / radius;
                const double radial = dx * dx + dz * dz;
                if (radial >= 1.) continue;
                std::uint8_t cover{};
                for (int y = y1; y > y0; --y) {
                    const int row = y - start_.y;
                    const double dy = (y - .5 - p.y) / height;
                    if (!section.contains(radial, dy, row)) continue;
                    const int i = row * 256 + z * 16 + x;
                    if (!visit(i)) continue;
                    auto& id = cells_[i];
                    if (id && (id == world_.grass || id == world_.mycelium)) cover = id;
                    if (!c.target.test(id)) continue;
                    const auto material = fill(c, x, y, z);
                    if (!material) continue;
                    id = *material;
                    if (cover && !(world_.dry_cover && *material && *material == world_.water) && world_.dirt && cells_[i - 256] == world_.dirt && c.kind != Config::Kind::nether)
                        cells_[i - 256] = cover;
                }
            }
        }
    }
};

struct Course {
    Point pos;
    float angle, incline;
    float turn{}, rise{};

    static float perturb(LevelRandom& random) {
        const float a = random.next_float();
        const float b = random.next_float();
        return (a - b) * random.next_float();
    }
    void advance(LevelRandom& random, float drag, bool gorge) {
        const float horizontal = table_cos(incline);
        pos.x += horizontal * table_cos(angle);
        pos.y += table_sin(incline);
        pos.z += horizontal * table_sin(angle);
        const float response = gorge ? .05f : .1f;
        incline = incline * drag + rise * response;
        angle += turn * response;
        rise *= gorge ? .8f : .9f;
        turn *= gorge ? .5f : .75f;
        rise += perturb(random) * 2.f;
        turn += perturb(random) * 4.f;
    }
};

struct Cavern {
    Window& output;
    const Config& config;
    double horizontal, vertical;
    Section section;

    void passage(LevelRandom random, Course path, int first, int last, float width, double aspect) const {
        const int fork = random.next_int(last / 2) + last / 4;
        const float drag = random.next_int(6) ? .7f : .92f;
        for (int step = first; step < last; ++step) {
            const double radius = 1.5 + table_sin(pi * step / last) * width;
            path.advance(random, drag, false);
            if (step == fork && width > 1.f) {
                // A side passage cannot branch again. Independent streams
                // keep one arm's placement from advancing the other arm.
                for (float side : {-1.f, 1.f}) {
                    LevelRandom child(random.next_long());
                    const float branch = .5f + .5f * random.next_float();
                    const Course next{path.pos, path.angle + pi * .5f * side, path.incline / 3.f};
                    passage(child, next, step, last, branch, 1.);
                }
                return;
            }
            if (!random.next_int(4)) continue;
            if (output.distant(path.pos, last - step, width)) return;
            output.cut(config, path.pos, radius * horizontal, radius * aspect * vertical, section);
        }
    }
};

Point origin(Chunk source, const Config& config, LevelRandom& stream) {
    const double x = source.x * 16 + stream.next_int(16);
    const double y = config.origin.sample(stream);
    const double z = source.z * 16 + stream.next_int(16);
    return {x, y, z};
}

void caves(Window& output, const Config& config, Chunk source, LevelRandom& stream) {
    const bool nether = config.kind == Config::Kind::nether;
    const int bound = stream.next_int(nether ? 10 : 15);
    const int attempts = stream.next_int(stream.next_int(bound + 1) + 1);
    for (int i = 0; i < attempts; ++i) {
        const Point start = origin(source, config, stream);
        const Cavern cave{output, config, config.horizontal.sample(stream), config.vertical.sample(stream),
                         {config.floor.sample(stream)}};
        int paths = 1;
        if (stream.next_int(4) == 0) {
            const double scale = config.stretch.sample(stream);
            const float size = 1.f + 6.f * stream.next_float();
            const double radius = 1.5 + size;
            output.cut(config, {start.x + 1., start.y, start.z}, radius, radius * scale, cave.section);
            paths += stream.next_int(4);
        }
        for (int n = 0; n < paths; ++n) {
            const float heading = stream.next_float() * (2.f * pi);
            const float incline = (stream.next_float() - .5f) / 4.f;
            float width = stream.next_float() * 2.f;
            width += stream.next_float();
            if (nether) width *= 2.f;
            else if (!stream.next_int(10)) {
                const float factor = stream.next_float();
                width *= 1.f + factor * stream.next_float() * 3.f;
            }
            const int steps = extent - stream.next_int(extent / 4);
            cave.passage(LevelRandom(stream.next_long()), {start, heading, incline}, 0, steps, width, nether ? 5. : 1.);
        }
    }
}

void canyon(Window& output, const Config& config, Chunk source, LevelRandom& stream, int rows) {
    const auto start = origin(source, config, stream);
    const float heading = stream.next_float() * (2.f * pi);
    Course path{start, heading, config.tilt.sample(stream)};
    const float vertical = config.stretch.sample(stream);
    const float thickness = config.thickness.sample(stream);
    const int steps = static_cast<int>(extent * config.distance.sample(stream));
    LevelRandom random(stream.next_long());
    std::array<float, 384> bands;
    float band{};
    for (int i = 0; i < rows; ++i) {
        if (!i || !random.next_int(config.smooth)) {
            const float weight = random.next_float();
            band = 1.f + weight * random.next_float();
        }
        bands[i] = band * band;
    }
    const Section section{0., std::span(bands).first(rows)};
    for (int i = 0; i < steps; ++i) {
        const double scale = 1.5 + table_sin(pi * i / steps) * thickness;
        const double width = scale * config.horizontal.sample(random);
        const float along = 1.f - std::abs(.5f - static_cast<float>(i) / steps) * 2.f;
        const float factor = config.base + config.center * along;
        const double height = scale * vertical * factor * (.75f + random.next_float() * .25f);
        path.advance(random, .7f, true);
        if (!random.next_int(4)) continue;
        if (output.distant(path.pos, steps - i, thickness)) return;
        output.cut(config, path.pos, width, height, section);
    }
}
} // namespace

void Program::apply(contracts::ChunkPos pos, gameplay::Terrain::Cells& cells) const {
    if (empty()) return;
    constexpr auto border = contracts::world_border / 16;
    const auto valid = [](Chunk p) {
        return p.x >= -border && p.z >= -border && p.x < border && p.z < border;
    };
    if (!valid(pos) || shape.height <= 0 || shape.height > 384 ||
        cells.size() < static_cast<std::size_t>(shape.height) * 256)
        throw std::invalid_argument("carver window outside profile");
    Window window(*this, pos, cells);
    std::vector<Salt> salts;
    for (const auto& list : sequences)
        while (salts.size() < list.size()) salts.emplace_back(seed + salts.size());
    const int sample_row = std::clamp(-shape.min_y, 0, shape.height - 1) / 4;
    for (int x = pos.x - reach; x <= pos.x + reach; ++x) {
        for (int z = pos.z - reach; z <= pos.z + reach; ++z) {
            const Chunk source{x, z};
            if (!valid(source)) continue;
            const std::size_t biome = biomes ? sources->get(source, [&] {
                return biomes->cell(source, sample_row * 16);
            }) : 0;
            const auto& list = sequences.at(biome);
            for (std::size_t i = 0; i < list.size(); ++i) {
                auto stream = salts[i].stream(source);
                const auto& config = definitions[list[i]];
                if (stream.next_float() > config.chance) continue;
                if (config.kind == Config::Kind::canyon) canyon(window, config, source, stream, shape.height);
                else caves(window, config, source, stream);
            }
        }
    }
}

} // namespace circuit::server::carving
