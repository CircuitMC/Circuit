// SPDX-License-Identifier: AGPL-3.0-only
#include "density.hpp"
#include <circuit/protocol/codec.hpp>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace circuit::server {
namespace {
using auth::Json;
using Kind = Json::Kind;
using Profile = std::vector<double>;
using Values = std::shared_ptr<const Profile>;

[[noreturn]] void invalid(std::string_view reason) {
    throw std::invalid_argument("vertical density: " + std::string(reason));
}

const Json& field(const Json& obj, std::string_view name) {
    const auto* child = obj.find(name);
    if (!child || std::ranges::count_if(obj.members(), [name](const auto& r) { return r.first == name; }) != 1)
        invalid(name);
    return *child;
}

double number(const Json& value) {
    if (value.kind() != Kind::number || !(std::abs(value.as_number()) <= 1'000'000.)) invalid("number out of bounds");
    return value.as_number();
}

int endpoint(const Json& value) {
    const auto n = number(value);
    if (std::trunc(n) != n || n < -4064 || n > 4062) invalid("invalid gradient endpoint");
    return static_cast<int>(n);
}

std::string identifier(const Json& value) {
    if (value.kind() != Kind::string) invalid("expected identifier");
    const auto& id = value.as_string();
    if (id.size() > 256 || !protocol::valid_identifier(id) || id.front() == ':') invalid("invalid identifier");
    const auto key = id.contains(':') ? id : "minecraft:" + id;
    auto path = std::string_view(key).substr(key.find(':') + 1);
    while (true) {
        const auto end = path.find('/');
        const auto part = path.substr(0, end);
        if (part.empty() || part == "." || part == "..") invalid("invalid resource path");
        if (end == path.npos) break;
        path.remove_prefix(end + 1);
    }
    return key;
}

// Compile one column, including the boundary immediately above it for
// interpolated cells. Named expressions share their numerical result.
// A reserved but empty entry marks the current dependency path.
class Column {
public:
    Column(const std::map<std::string, std::string>& definitions, contracts::WorldShape shape, int cell_height)
        : resources_(definitions), start_(shape.min_y), count_(shape.height), cell_(cell_height) {}

    Values evaluate(const Json& obj, unsigned depth = 0) {
        if (depth >= 64 || !budget_) invalid("expression budget exceeded");
        --budget_;
        if (obj.kind() == Kind::number) return constant(number(obj));
        if (obj.kind() == Kind::string) return reference(identifier(obj), depth + 1);
        if (obj.kind() != Kind::object || obj.members().size() > 6) invalid("invalid expression");
        const auto op = identifier(field(obj, "type"));
        const auto fields = [&](std::size_t n) {
            if (obj.members().size() != n) invalid("unexpected fields");
        };
        const auto input = [&](std::string_view name) { return evaluate(field(obj, name), depth + 1); };
        const auto scalar = [&](std::string_view name) { return number(field(obj, name)); };
        // These presets have no structures or boundary with legacy terrain.
        if (op == "minecraft:blend_alpha" || op == "minecraft:blend_offset" || op == "minecraft:beardifier") {
            fields(1);
            return constant(op == "minecraft:blend_alpha" ? 1. : 0.);
        }
        if (op == "minecraft:blend_density") {
            fields(2);
            return input("argument");
        }
        if (op == "minecraft:constant") {
            fields(2);
            return constant(scalar("argument"));
        }
        if (op == "minecraft:y_clamped_gradient") {
            fields(5);
            const int lo = endpoint(field(obj, "from_y")), hi = endpoint(field(obj, "to_y"));
            if (hi <= lo) invalid("non-increasing gradient");
            const double a = scalar("from_value"), b = scalar("to_value");
            return sample([&](int i) {
                const int y = start_ + i;
                if (y < lo) return a;
                if (y > hi) return b;
                return a + static_cast<double>(y - lo) / (hi - lo) * (b - a);
            });
        }
        if (op == "minecraft:range_choice") {
            fields(6);
            const auto test = input("input");
            const auto lo = scalar("min_inclusive"), hi = scalar("max_exclusive");
            const auto yes = input("when_in_range"), no = input("when_out_of_range");
            return sample([&](int i) { return ((*test)[i] >= lo && (*test)[i] < hi ? *yes : *no)[i]; });
        }
        if (op == "minecraft:clamp") {
            fields(4);
            const auto values = input("input");
            const double lo = scalar("min"), hi = scalar("max");
            if (lo > hi) invalid("inverted bounds");
            return sample([&](int i) { return std::clamp((*values)[i], lo, hi); });
        }
        if (op == "minecraft:add" || op == "minecraft:mul" || op == "minecraft:min" || op == "minecraft:max") {
            fields(3);
            const auto a = input("argument1"), b = input("argument2");
            if (op == "minecraft:add") return sample([&](int i) { return (*a)[i] + (*b)[i]; });
            if (op == "minecraft:mul") return sample([&](int i) { return (*a)[i] * (*b)[i]; });
            if (op == "minecraft:min") return sample([&](int i) { return std::min((*a)[i], (*b)[i]); });
            return sample([&](int i) { return std::max((*a)[i], (*b)[i]); });
        }
        fields(2);
        const auto arg = input("argument");
        if (op == "minecraft:interpolated") {
            return sample([&](int i) {
                const auto offset = i % cell_;
                if (!offset) return (*arg)[i];
                const double a = (*arg)[i - offset], b = (*arg)[i - offset + cell_];
                return a + static_cast<double>(offset) / cell_ * (b - a);
            });
        }
        if (op == "minecraft:cache_once" || op == "minecraft:cache_all_in_cell") return arg;
        if (op == "minecraft:abs") return sample([&](int i) { return std::abs((*arg)[i]); });
        if (op == "minecraft:square") return sample([&](int i) { return (*arg)[i] * (*arg)[i]; });
        if (op == "minecraft:cube") return sample([&](int i) { return (*arg)[i] * (*arg)[i] * (*arg)[i]; });
        if (op == "minecraft:half_negative" || op == "minecraft:quarter_negative") {
            const double factor = op == "minecraft:half_negative" ? .5 : .25;
            return sample([&](int i) { return (*arg)[i] < 0. ? (*arg)[i] * factor : (*arg)[i]; });
        }
        if (op == "minecraft:squeeze") {
            return sample([&](int i) {
                const double x = std::clamp((*arg)[i], -1., 1.);
                return x * .5 - x * x * x / 24.;
            });
        }
        invalid("unknown or spatial expression");
    }

private:
    const std::map<std::string, std::string>& resources_;
    int start_, count_, cell_;
    std::map<std::string, Values> values_;
    std::size_t budget_{2048}, bytes_{1024 * 1024};

    Values reference(const std::string& key, unsigned depth) {
        auto [it, fresh] = values_.try_emplace(key);
        if (!fresh) {
            if (!it->second) invalid("cyclic reference");
            return it->second;
        }
        const auto file = resources_.find(key);
        if (file == resources_.end()) invalid("missing density function");
        if (file->second.size() > bytes_) invalid("resource budget exceeded");
        bytes_ -= file->second.size();
        const auto expression = Json::parse(file->second);
        if (!expression) invalid("invalid density resource");
        it->second = evaluate(*expression, depth);
        return it->second;
    }

    Values constant(double value) const { return std::make_shared<Profile>(count_ + 1, value); }

    template <class F>
    Values sample(F fn) const {
        auto result = std::make_shared<Profile>(count_ + 1);
        for (int i = 0; i <= count_; ++i) {
            const double value = fn(i);
            if (!std::isfinite(value)) invalid("non-finite sample");
            (*result)[i] = value;
        }
        return result;
    }
};
} // namespace

std::expected<std::vector<double>, std::string> vertical_density(
    const auth::Json& expression, const std::map<std::string, std::string>& definitions,
    contracts::WorldShape shape, int cell_height) {
    if (shape.height <= 0 || shape.height > 4064 || shape.height % 16 || shape.min_y < -4064 ||
        shape.min_y > 4062 - shape.height || cell_height <= 0 || cell_height > 16 || cell_height % 4 ||
        shape.height % cell_height || shape.min_y % cell_height)
        return std::unexpected("vertical density: invalid sampling interval");
    try {
        const auto result = Column(definitions, shape, cell_height).evaluate(expression);
        return Profile(result->begin(), result->end() - 1);
    } catch (const std::invalid_argument& error) {
        return std::unexpected(error.what());
    }
}

} // namespace circuit::server
