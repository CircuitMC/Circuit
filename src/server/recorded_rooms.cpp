// SPDX-License-Identifier: AGPL-3.0-only
#include "recorded_rooms.hpp"
#include "structure_fortress.hpp"
#include "structure_json.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/rules.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <algorithm>
#include <optional>
#include <string>

namespace circuit::server::jigsaw {
namespace {
using contracts::Direction;
using features::Slot;
using structure_json::bad;
using Property = gameplay::registry::Property;

// The world directions of +x, -x, +z and -z for each bearing.
constexpr std::string_view compass[4][4]{{"east", "west", "south", "north"}, {"south", "north", "west", "east"},
                                         {"east", "west", "north", "south"}, {"south", "north", "east", "west"}};
constexpr std::pair<Direction, std::string_view> around[]{{Direction::south, "south"}, {Direction::west, "west"},
                                                          {Direction::north, "north"}, {Direction::east, "east"}};
constexpr std::string_view local[]{"+x", "-x", "+z", "-z"};

std::string world_word(std::string_view word, unsigned bearing) {
    const auto at = std::ranges::find(local, word);
    return std::string(at == std::end(local) ? word : compass[bearing][at - std::begin(local)]);
}

Slot state_of(features::Program& program, std::string_view text, unsigned bearing) {
    const auto open = text.find('[');
    const std::string name = "minecraft:" + std::string(text.substr(0, open));
    std::vector<Property> fields;
    for (auto rest = open == text.npos ? std::string_view{} : text.substr(open + 1, text.size() - open - 2); !rest.empty();) {
        const auto field = rest.substr(0, rest.find(','));
        rest.remove_prefix(std::min(field.size() + 1, rest.size()));
        const auto equal = field.find('=');
        if (equal == field.npos) bad("invalid recorded state");
        const auto key = field.substr(0, equal);
        auto value = world_word(field.substr(equal + 1), bearing);
        if (key == "axis" && value != "y" && bearing % 2) value = value == "x" ? "z" : "x";
        if ((key == "shape" || key == "hinge") && bearing >= 2) {
            // These two frames are mirrored.
            if (const auto left = value.find("left"); left != value.npos) value.replace(left, 4, "right");
            else if (const auto right = value.find("right"); right != value.npos) value.replace(right, 5, "left");
        }
        fields.emplace_back(world_word(key, bearing), std::move(value));
    }
    return program.materials.add(program.release, name, fields);
}
} // namespace

RoomStates::RoomStates(features::Program& program, std::span<const std::string_view> states) {
    for (unsigned bearing = 0; bearing < 4; ++bearing)
        for (const auto text : states) slots_[bearing].push_back(state_of(program, text, bearing));
    for (std::size_t i = 0; i < states.size(); ++i) {
        if (!states[i].ends_with("_fence") && !states[i].ends_with("_bars")) continue;
        auto& [plain, forms] = joined_.emplace_back(slots_[0][i], std::array<Slot, 16>{});
        for (unsigned bits = 0; bits < 16; ++bits) {
            std::vector<Property> sides;
            for (unsigned n = 0; n < 4; ++n) sides.emplace_back(around[n].second, bits >> n & 1 ? "true" : "false");
            forms[bits] = program.materials.add(program.release, "minecraft:" + std::string(states[i]), sides);
        }
    }
}

const std::array<Slot, 16>* RoomStates::forms(Slot slot) const {
    const auto at = std::ranges::find(joined_, slot, &decltype(joined_)::value_type::first);
    return at == joined_.end() ? nullptr : &at->second;
}

void lay(features::Window& view, const Piece& piece, const RoomPlan& plan, const RoomStates& states, Slot support) {
    const auto bearing = static_cast<unsigned>(piece.rotation);
    for (const auto& box : plan.boxes)
        for (int x = box.x0; x <= box.x1; ++x)
            for (int z = box.z0; z <= box.z1; ++z) {
                auto site = fortress_point(piece, x, box.y0, z);
                if (chunk_of(site) != view.source) continue;
                for (int y = box.y0; y <= box.y1; ++y, ++site.y)
                    if (!view.stamp(site, states.at(bearing, box.state))) bad("a recorded room outside its dimension");
            }
    for (const auto& foot : plan.feet)
        for (int x = foot.x0; x <= foot.x1; ++x)
            for (int z = foot.z0; z <= foot.z1; ++z) {
                auto site = fortress_point(piece, x, -1, z);
                if (chunk_of(site) != view.source) continue;
                while (site.y > view.plan.shape.min_y + 1) {
                    const auto& below = view.at(site);
                    if (!below.air && !below.fluid() && !below.replaceable) break;
                    if (!view.stamp(site, support)) bad("invalid support of a recorded room");
                    --site.y;
                }
            }
}

void join(features::Window& view, const Piece& piece, const RoomPlan& plan, const RoomStates& states) {
    const auto bearing = static_cast<unsigned>(piece.rotation);
    const auto& blocks = view.plan.materials;
    // Inside the piece its own table answers, also for the next column.
    const auto planned = [&](int x, int y, int z) -> std::optional<Slot> {
        for (const auto& box : plan.boxes)
            if (x >= box.x0 && x <= box.x1 && y >= box.y0 && y <= box.y1 && z >= box.z0 && z <= box.z1)
                return states.at(bearing, box.state);
        return {};
    };
    for (const auto& box : plan.boxes) {
        const auto plain = states.at(bearing, box.state);
        const auto* forms = states.forms(plain);
        if (!forms) continue;
        for (int x = box.x0; x <= box.x1; ++x)
            for (int z = box.z0; z <= box.z1; ++z)
                for (int y = box.y0; y <= box.y1; ++y) {
                    const auto site = fortress_point(piece, x, y, z);
                    if (chunk_of(site) != view.source || view.get(site) != plain) continue;
                    unsigned bits{};
                    for (const auto& [dx, dz] : {std::pair{1, 0}, {-1, 0}, {0, 1}, {0, -1}}) {
                        const auto next = fortress_point(piece, x + dx, y, z + dz);
                        const unsigned n = next.z > site.z ? 0 : next.x < site.x ? 1 : next.z < site.z ? 2 : 3;
                        auto beside = chunk_of(next) == view.source ? std::optional(view.get(next)) : planned(x + dx, y, z + dz);
                        if (!beside) {
                            if (!view.plan.ground) continue; // a flat layer sees its own column
                            beside = view.get(next);
                        }
                        if (gameplay::connector_joins(blocks[plain].block, blocks[*beside].block, around[n].first)) bits |= 1u << n;
                    }
                    if (bits && !view.stamp(site, (*forms)[bits])) bad("a recorded fence outside its dimension");
                }
    }
}
} // namespace circuit::server::jigsaw
