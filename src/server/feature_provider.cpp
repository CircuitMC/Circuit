// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_program.hpp"
#include "density_json.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace circuit::server::features {

double Stream::precise() {
    if (level) return level->next_double();
    const auto high = source.next_long() >> 38;
    const auto low = source.next_long() >> 37;
    return static_cast<double>((high << 27) + low) * 0x1.0p-53;
}

double Stream::normal() {
    if (other) {
        const auto value = *other;
        other.reset();
        return value;
    }
    for (;;) {
        const double a = 2. * precise() - 1.;
        const double b = 2. * precise() - 1.;
        const double radius = a * a + b * b;
        if (radius == 0. || radius >= 1.) continue;
        const auto length = std::sqrt(-2. * std::log(radius) / radius);
        other = b * length;
        return a * length;
    }
}

namespace {
using namespace density_json;
Draw fixed(int n) { return [n](Stream&) { return n; }; }

int anchor(const Json& value, contracts::WorldShape shape) {
    if (value.kind() != Kind::object || value.members().size() != 1) unsupported("vertical feature anchor");
    const auto& key = value.members().front().first;
    if (key == "absolute") return integer(value, key, -4064, 4062);
    // Built-in diamond and redstone ores start below the lowest layer.
    const int offset = integer(value, key, -4064, 4062);
    if (key == "above_bottom") return shape.min_y + offset;
    if (key == "below_top") return shape.min_y + shape.height - 1 - offset;
    unsupported("feature height anchor");
}

template<class Compile>
Draw distribution(const Json& node, Compile compile) {
    const auto& list = field(node, "distribution");
    if (node.members().size() != 2 || list.kind() != Kind::array || list.items().empty() || list.items().size() > 128)
        unsupported("weighted feature provider");
    int sum{};
    std::vector<std::pair<int, Draw>> options;
    for (const auto& entry : list.items()) {
        if (entry.kind() != Kind::object || entry.members().size() != 2) unsupported("weighted feature choice");
        sum += integer(entry, "weight", 1, std::numeric_limits<int>::max() - sum);
        options.emplace_back(sum, compile(field(entry, "data")));
    }
    return [options = std::move(options), sum](Stream& stream) {
        const int n = stream.below(sum);
        for (const auto& [end, draw] : options) if (n < end) return draw(stream);
        throw std::logic_error("invalid cumulative weight");
    };
}

Draw uniform(int first, int last) {
    return [first, width = last - first + 1](Stream& stream) { return first + stream.below(width); };
}
} // namespace

Draw provider(const Json& node, int first, int last, int depth) {
    if (depth > 12 || first < -1048576 || last > 1048576 || first > last) unsupported("feature provider limit");
    if (node.kind() == Kind::number) {
        const auto n = node.as_number();
        if (n < first || n > last || n != std::trunc(n)) unsupported("integer feature value");
        return fixed(static_cast<int>(n));
    }
    const auto& id = text(node, "type");
    const auto count = node.members().size();
    if (id == "minecraft:constant" && count == 2) return fixed(integer(node, "value", first, last));
    if (id == "minecraft:weighted_list")
        return distribution(node, [=](const Json& entry) { return provider(entry, first, last, depth + 1); });
    const int low = integer(node, "min_inclusive", first, last);
    const int high = integer(node, "max_inclusive", low, last);
    if (id == "minecraft:uniform" && count == 3) return uniform(low, high);
    if (id == "minecraft:biased_to_bottom" && count == 3) {
        return [low, high](Stream& stream) { return low + stream.below(1 + stream.below(high - low + 1)); };
    }
    if (id == "minecraft:clamped" && count == 4) {
        auto source = provider(field(node, "source"), -1048576, 1048576, depth + 1);
        return [source = std::move(source), low, high](Stream& stream) { return std::clamp(source(stream), low, high); };
    }
    if (id == "minecraft:clamped_normal" && count == 5) {
        const auto mean = static_cast<float>(number(node, "mean", -1e6, 1e6));
        const auto deviation = static_cast<float>(number(node, "deviation", 0., 1e6));
        return [mean, deviation, low, high](Stream& stream) {
            const auto n = mean + static_cast<float>(stream.normal()) * deviation;
            return static_cast<int>(std::clamp(n, static_cast<float>(low), static_cast<float>(high)));
        };
    }
    unsupported("integer feature provider");
}

Draw altitude(const Json& node, contracts::WorldShape shape, bool placement, int depth) {
    if (depth > 12) unsupported("height provider depth");
    if (!node.find("type")) return fixed(anchor(node, shape));
    const auto& id = text(node, "type");
    const auto count = node.members().size();
    if (id == "minecraft:constant" && count == 2) return fixed(anchor(field(node, "value"), shape));
    if (id == "minecraft:weighted_list")
        return distribution(node, [=](const Json& entry) { return altitude(entry, shape, placement, depth + 1); });
    const int low = anchor(field(node, "min_inclusive"), shape);
    const int high = anchor(field(node, "max_inclusive"), shape);
    if (high < low) unsupported("empty feature height interval");
    if (id == "minecraft:uniform" && count == 3) return uniform(low, high);
    if (id == "minecraft:trapezoid" && count == 3u + bool(node.find("plateau"))) {
        const int level = count == 4 ? integer(node, "plateau", 0, 8192) : 0;
        if (level >= high - low) return uniform(low, high);
        const int delta = (high - low - level) / 2;
        return [low, high, delta](Stream& stream) {
            const int base = low + stream.below(high - low - delta + 1);
            return base + stream.below(delta + 1);
        };
    }
    if ((id == "minecraft:biased_to_bottom" || id == "minecraft:very_biased_to_bottom") &&
        count == 3u + bool(node.find("inner"))) {
        const int bias = count == 4 ? integer(node, "inner", 1, 8192) : 1;
        if (high - low < bias) return fixed(low);
        const bool strong = id == "minecraft:very_biased_to_bottom";
        return [low, high, bias, strong, placement](Stream& stream) {
            int bound = stream.below(high - low - bias + 1);
            // Recorded lava springs: the second draw keeps the inner part too.
            if (strong) bound = stream.below(bound + (placement ? bias : 1));
            return low + stream.below(bound + bias);
        };
    }
    unsupported("feature height provider");
}

} // namespace circuit::server::features
