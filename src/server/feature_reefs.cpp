// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_faces.hpp"

namespace circuit::server::features {
namespace {
using namespace caves;

enum class ReefKind { tree, claw, mushroom };

std::vector<Slot> catalogue(const Compiler& c, std::string_view tag, std::initializer_list<const char*> endings) {
    std::vector<Slot> slots;
    if (const auto* names = c.packs.ordered_tag("block", tag)) {
        if (names->empty() || names->size() > 256) unsupported("coral palette");
        for (const auto& key : *names) slots.push_back(c.block(key));
    } else {
        for (const auto suffix : endings)
            for (const auto type : {"tube", "brain", "bubble", "fire", "horn"})
                slots.push_back(c.block(std::string("minecraft:") + type + suffix));
    }
    return slots;
}

struct Reef {
    ReefKind kind;
    std::vector<Slot> rock, buds;
    std::vector<std::array<Slot, 4>> fans;
    std::array<Slot, 4> pickles;
    Reef(const Compiler& c, ReefKind shape)
        : kind(shape), rock(catalogue(c, "minecraft:coral_blocks", {"_coral_block"})),
          buds(catalogue(c, "minecraft:corals", {"_coral", "_coral_fan"})) {
        auto& table = c.plan.materials;
        for (const auto type : catalogue(c, "minecraft:wall_corals", {"_coral_wall_fan"})) {
            auto& colors = fans.emplace_back();
            for (std::size_t i = 0; i < sides.size(); ++i) colors[i] = table.alter(type, "facing", faces[i]);
        }
        const auto pickle = c.block("minecraft:sea_pickle");
        for (int i = 0; i < 4; ++i) pickles[i] = table.alter(pickle, "pickles", std::to_string(i + 1));
    }

    bool operator()(Window& view, Site root, Stream& rng) const {
        const auto material = rock[rng.below(static_cast<int>(rock.size()))];
        const auto water = [&](Site q) { return view.at(q).name == "water"; };
        const auto shoot = [&](Site q) {
            view.consume();
            if (!water(q) && std::ranges::find(buds, view.get(q)) == buds.end()) return false;
            if (!water(up(q)) || !view.put(q, material)) return false;
            if (rng.unit() < .25f) view.put(up(q), buds[rng.below(static_cast<int>(buds.size()))]);
            else if (rng.unit() < .05f) view.put(up(q), pickles[rng.below(4)]);
            // Draw for each face even if a preceding branch blocked it.
            for (std::size_t i = 0; i < sides.size(); ++i) {
                const auto beside = q.relative(sides[i]);
                if (rng.unit() < .2f && water(beside))
                    view.put(beside, fans[rng.below(static_cast<int>(fans.size()))][i]);
            }
            return true;
        };
        switch (kind) {
        case ReefKind::tree: {
            const int height = 1 + rng.below(3);
            for (int y = 0; y < height; ++y) if (!shoot(up(root, y))) return y > 0;
            auto order = sides;
            const int count = 2 + rng.below(3);
            mix(order, rng);
            for (int j = 0; j < count; ++j) {
                auto tip = up(root, height).relative(order[j]);
                const int length = 2 + rng.below(5);
                int rise{};
                for (int n = 0; n < length && shoot(tip); ++n) {
                    tip = up(tip);
                    ++rise;
                    if (n == 0 || (rise >= 2 && rng.unit() < .25f)) {
                        tip = tip.relative(order[j]);
                        rise = 0;
                    }
                }
            }
            break;
        }
        case ReefKind::claw: {
            if (!shoot(root)) return false;
            const int forward = rng.below(4), count = 2 + rng.below(2);
            std::array order{sides[forward], sides[(forward + 1) % 4], sides[(forward + 3) % 4]};
            mix(order, rng);
            for (int j = 0; j < count; ++j) {
                auto first = order[j];
                auto q = root.relative(first);
                const int base = 1 + rng.below(2);
                const bool middle = first == sides[forward];
                if (!middle) {
                    q = up(q);
                    if (rng.below(2)) first = Direction::up;
                }
                const int length = (middle ? 2 : 3) + rng.below(3);
                for (int n = 0; n < base && shoot(q); ++n) q = q.relative(first);
                q = up(q.relative(contracts::opposite(first)));
                for (int n = 0; n < length; ++n) {
                    q = q.relative(sides[forward]);
                    if (!shoot(q)) break;
                    if (rng.unit() < .25f) q = up(q);
                }
            }
            break;
        }
        case ReefKind::mushroom: {
            const int height = 3 + rng.below(3), width = 3 + rng.below(3), depth = 3 + rng.below(3);
            const int sink = 1 + rng.below(3);
            for (int x = 0; x <= width; ++x) for (int y = 0; y <= height; ++y)
                for (int z = 0; z <= depth; ++z) {
                    const int boundaries = (x == 0 || x == width) + (y == 0 || y == height) + (z == 0 || z == depth);
                    if (boundaries == 1 && rng.unit() >= .1f) shoot(shift(root, x, y - sink, z));
                }
            break;
        }
        }
        return true;
    }
};
} // namespace

Action Compiler::reefs(std::string_view id, const Json& data) const {
    if (data.kind() != Kind::object || !data.members().empty()) return {};
    if (id == "minecraft:coral_tree") return Reef(*this, ReefKind::tree);
    if (id == "minecraft:coral_claw") return Reef(*this, ReefKind::claw);
    if (id == "minecraft:coral_mushroom") return Reef(*this, ReefKind::mushroom);
    return {};
}
} // namespace circuit::server::features
