// SPDX-License-Identifier: AGPL-3.0-only
// What others hear of a walking player, replayed from the recordings of
// official servers (tools/probe/topics/seen/steps).
#include "probe.hpp"
#include "../support/placement_scenes.hpp"
#include "../../src/view/footsteps.hpp"
#include <cmath>

namespace circuit::test {
namespace {
using contracts::BlockPos;
using contracts::Vec3;
using gameplay::BlockState;
namespace footsteps = view::footsteps;

// The strip of a scene. Blocks that cannot stay there are gone.
struct Strip {
    BlockState floor{gameplay::blocks::stone()}, top{gameplay::blocks::air()};
    bool ladder{};
    Strip(const std::string& scene, std::string_view release) {
        if (scene.find("ladder") != std::string::npos && !scene.starts_with("on ")) {
            ladder = true;
            top = scenes::state_of(release, "ladder");
        } else if (scene == "carpet over wool") {
            floor = scenes::state_of(release, "white_wool");
            top = scenes::state_of(release, "white_carpet");
        } else if (scene.starts_with("on ")) floor = scenes::state_of(release, scene.substr(3));
        else if (const auto end = scene.find(" over stone"); end != std::string::npos) {
            const auto name = scene.substr(3, end - 3);
            static const std::set<std::string> lost{"lily_pad", "pink_petals", "leaf_litter", "sculk_vein"};
            if (!lost.contains(name)) top = scenes::state_of(release, name);
        }
    }
    BlockState read(BlockPos at, double feet) const {
        if (at.y == -61) return feet <= -61 ? gameplay::blocks::air() : floor;
        if (at.y < -61) return gameplay::blocks::stone();
        return ladder || at.y == -60 ? top : gameplay::blocks::air();
    }
};

void replay(const std::string& version, std::int32_t protocol) {
    int compared{};
    replay_probe("seen/steps", version, [&](const std::string& scene, const auth::Json& value) -> std::string {
        const Strip strip(scene, "java-" + version);
        const auto& rows = value.items();
        const auto cell = [](const auth::Json& row, std::size_t i) { return row.items()[i].as_number(); };
        for (std::size_t i = 0; i < rows.size();) {
            // A hop has its height in front.
            const std::size_t skip = rows[i].items()[0].kind() == auth::Json::Kind::string ? 0 : 1;
            const Vec3 at{cell(rows[i], skip + 2), cell(rows[i], skip + 3), cell(rows[i], skip + 4)};
            bool wet{};
            std::vector<std::string> told;
            for (; i < rows.size() && cell(rows[i], skip + 2) == at.x && cell(rows[i], skip + 3) == at.y; ++i) {
                const auto& name = rows[i].items()[skip].as_string();
                wet |= name == "entity.player.swim";
                if (!name.ends_with(".step")) continue;
                const auto line = std::format("{} {:.3f} {:.3f}", name, cell(rows[i], skip + 5), cell(rows[i], skip + 6));
                // Two steps can fall on one rounded place.
                if (!std::ranges::contains(told, line)) told.push_back(line);
            }
            if (told.empty()) continue;
            const auto floor = footsteps::floor_at(at, !strip.ladder, wet, [&](BlockPos p) { return strip.read(p, at.y); });
            std::vector<std::string> own;
            for (const auto& sound : footsteps::steps(floor, protocol))
                own.push_back(std::format("{} {:.3f} {:.3f}", sound.name, sound.volume, sound.pitch));
            ++compared;
            if (own != told) {
                std::string text = std::format("at {} {}: official", at.x, at.y);
                for (const auto& line : told) text += " [" + line + "]";
                text += ", own";
                for (const auto& line : own) text += " [" + line + "]";
                return text;
            }
        }
        return {};
    });
    require(compared > 300, "the recording has steps");
}

CIRCUIT_TEST("steps sound like the floor of the recordings, 1.21.4") { replay("1.21.4", 769); }
CIRCUIT_TEST("steps sound like the floor of the recordings, 1.21.8") { replay("1.21.8", 772); }
} // namespace
} // namespace circuit::test
