// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
// What a click with a block item does on the official servers, as the probes
// blocks/placing_* recorded it (tests/fixtures/placement/scenes-*.txt).
#include "check.hpp"
#include "scenario.hpp"
#include <circuit/gameplay/physics.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <numbers>
#include <optional>
#include <ranges>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::test::scenes {

struct Cell {
    BlockPos at;
    std::string state;
};
struct Scene {
    std::string name;
    float yaw{}, pitch{};
    bool sneaking{}, item_use{};
    BlockPos clicked;
    Direction face{};
    std::array<float, 3> cursor{};
    std::vector<Cell> cells;
};
struct Outcome {
    int left{};
    std::string cells;
    bool operator==(const Outcome&) const = default;
};
// By scene, whether in creative mode.
using Outcomes = std::map<std::pair<std::size_t, bool>, std::optional<Outcome>>;
struct Item {
    std::string own, count;
    Outcomes outcomes;
};
struct Recording {
    std::vector<Scene> scenes;
    std::map<std::string, Item> items;
};

inline std::vector<std::string> split(const std::string& text, char by) {
    std::vector<std::string> out;
    for (const auto part : std::views::split(text, by)) out.emplace_back(part.begin(), part.end());
    return out;
}

inline BlockPos cell(const std::string& text) {
    std::istringstream in(text);
    BlockPos p;
    require(bool(in >> p.x >> p.y >> p.z), text);
    return p;
}

// Adds the lines of a file: the scenes and items of 1.21.8, then for 1.21.4
// the outcomes that differ (`skip`: the scene or item does not exist there).
inline void read(Recording& r, std::string_view file) {
    std::ifstream in(std::filesystem::path(CIRCUIT_SOURCE_DIR) / "tests/fixtures/placement" / file);
    require(in.is_open(), std::string(file));
    Item* item = nullptr;
    for (std::string line; std::getline(in, line);) {
        if (line.empty() || line.front() == '#') continue;
        const auto f = split(line, '|');
        if (f[0] == "scene") {
            require(f.size() == 7, line);
            Scene s;
            s.name = f[1];
            std::istringstream look(f[2]);
            require(bool(look >> s.yaw >> s.pitch), line);
            s.sneaking = f[3] == "sneaking";
            s.item_use = f[3] == "item";
            std::istringstream click(f[4]);
            int face{};
            require(bool(click >> s.clicked.x >> s.clicked.y >> s.clicked.z >> face >> s.cursor[0] >> s.cursor[1] >> s.cursor[2]), line);
            s.face = static_cast<Direction>(face);
            for (const auto& c : split(f[5], ';')) {
                const auto eq = c.find('=');
                s.cells.push_back({cell(c.substr(0, eq)), c.substr(eq + 1)});
            }
            r.scenes.push_back(std::move(s));
        } else if (f[0] == "item") {
            item = &r.items[f[1]];
            if (f.size() > 2) item->own = f[2], item->count = f[3];
        } else {
            require(item && f.size() == 5 && (f[0] == "put" || f[0] == "skip"), line);
            for (const auto& span : split(f[4], ' ')) {
                const auto ends = split(span, '-');
                for (auto i = std::stoul(ends.front()); i <= std::stoul(ends.back()); ++i) {
                    auto& to = item->outcomes[{i, f[1] == "creative"}];
                    if (f[0] == "skip") to.reset();
                    else to = Outcome{std::stoi(f[2]), f[3]};
                }
            }
        }
    }
}

inline BlockState state_of(std::string_view release, const std::string& notation) {
    const auto open = notation.find('[');
    const auto block = registry::find_block(release, notation.substr(0, open));
    require(block.has_value(), notation);
    auto props = registry::properties(registry::block(*block).default_state);
    if (open != std::string::npos)
        for (const auto& p : split(notation.substr(open + 1, notation.size() - open - 2), ',')) {
            const auto it = std::ranges::find(props, p.substr(0, p.find('=')), &registry::Property::first);
            require(it != props.end(), notation);
            it->second = p.substr(p.find('=') + 1);
        }
    const auto state = registry::state_of(*block, props);
    require(state.has_value(), notation);
    const auto own = physics::modeled_state_of(*state);
    return own ? *own : BlockState::registered(*state);
}

// A state as the recordings name it: without the namespace, properties in order.
inline std::string notation_of(BlockState s) {
    auto text = block_notation(s);
    if (text.starts_with("minecraft:")) text.erase(0, 10);
    const auto open = text.find('[');
    if (open == std::string::npos) return text;
    auto props = split(text.substr(open + 1, text.size() - open - 2), ',');
    std::ranges::sort(props);
    std::string out = text.substr(0, open + 1);
    for (std::size_t i = 0; i < props.size(); ++i) out += (i ? "," : "") + props[i];
    return out + "]";
}

inline Recording read(std::string_view release) {
    Recording out;
    read(out, "scenes-1.21.8.txt");
    if (release != "1.21.8") read(out, "scenes-1.21.4-only.txt");
    return out;
}

inline BlockPos offset(BlockPos at, BlockPos by) { return {at.x + by.x, at.y + by.y, at.z + by.z}; }

// The cells of a scene around `target`. The recording's commands told a block
// they put down what is around it. It matters for those that look at their
// support a tick later: here they hear of it by the cell below changing.
inline std::vector<CommandBody> build(const Scene& scene, const Item& item, std::string_view release, BlockPos target) {
    static constexpr std::array<std::string_view, 5> looking{"cactus", "sugar_cane", "chorus_plant", "chorus_flower", "pointed_dripstone"};
    std::vector<CommandBody> out;
    std::map<BlockPos, BlockState> cells;
    for (auto [at, state] : scene.cells) {
        if (state.starts_with("$own")) state = item.own.substr(0, state == "$own" ? std::string::npos : item.own.find('[')) + state.substr(4);
        if (const auto count = state.find("$count"); count != std::string::npos) state.replace(count, 6, item.count);
        cells[at] = state_of(release, state);
        out.push_back(place(offset(target, at), cells[at]));
    }
    if (std::ranges::find(looking, item.own.substr(0, item.own.find('['))) == looking.end()) return out;
    for (const auto& [at, state] : scene.cells) {
        if (!state.starts_with("$own")) continue;
        const auto below = at.relative(Direction::down);
        const auto was = cells.contains(below) ? cells[below] : blocks::air();
        out.push_back(place(offset(target, below), was.is_air() ? blocks::stone() : blocks::air()));
        out.push_back(place(offset(target, below), was));
    }
    return out;
}

// The player stands three blocks south of `target` and looks as the scene says.
inline std::vector<CommandBody> stand(const Scene& scene, PlayerKey player, BlockPos target) {
    const Vec3 feet{target.x + 0.5, static_cast<double>(target.y), target.z + 3.5};
    return {PlayerPresence{player, feet}, PlayerMove{player, feet, scene.yaw, scene.pitch, true}};
}

// The click of a player who is three blocks south of `target`, with the item
// in the first hotbar slot, and the use of the item in hand that follows it.
inline std::vector<CommandBody> click(const Scene& scene, PlayerKey player, BlockPos target, bool creative) {
    // The nearest direction, as the session finds it.
    const auto radians = [](float degrees) { return degrees * std::numbers::pi / 180; };
    constexpr Direction facing[]{Direction::south, Direction::west, Direction::north, Direction::east};
    const auto front = facing[static_cast<int>(std::floor(scene.yaw / 90.0 + 0.5)) & 3];
    const auto along = std::cos(radians(scene.pitch)) * std::max(std::abs(std::sin(radians(scene.yaw))), std::abs(std::cos(radians(scene.yaw))));
    const auto look = std::abs(std::sin(radians(scene.pitch))) <= along ? front : scene.pitch < 0 ? Direction::up : Direction::down;
    PlayerUse use{player, 36, offset(target, scene.clicked), scene.face, front, look, scene.sneaking, !creative, 3, 3,
                  scene.cursor[0], scene.cursor[1], scene.cursor[2], scene.yaw};
    use.barred = true; // The recorded player was no operator.
    std::vector<CommandBody> out{use};
    if (scene.item_use) {
        PlayerUseItem in_hand{player, 36, {target.x + 0.5, target.y + 1.62, target.z + 3.5}, scene.yaw, scene.pitch, creative ? 5.0 : 4.5, !creative};
        in_hand.trace_view = true;
        out.push_back(in_hand);
    }
    return out;
}

} // namespace circuit::test::scenes
