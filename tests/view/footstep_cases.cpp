// SPDX-License-Identifier: AGPL-3.0-only
// What others hear of a walking player, replayed from the recordings of
// official servers (tools/probe/topics/seen/steps).
#include "probe.hpp"
#include "../support/placement_scenes.hpp"
#include "../../src/view/footsteps.hpp"
#include <circuit/gameplay/creature_attributes.hpp>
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
            static const std::set<std::string> lost{"lily_pad", "pink_petals", "sculk_vein"};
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
        const Strip strip(scene, version);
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

// A pushed creature walks a quarter of a block in each tick. Some turn off the
// planks, so each place may be a little further on.
void herd(const std::string& version, std::int32_t protocol) {
    int compared{};
    const auto wood = scenes::state_of(version, "oak_planks");
    replay_probe("seen/treads", version, [&](const std::string& scene, const auth::Json& value) -> std::string {
        const bool young = scene.starts_with("young ");
        const auto name = "minecraft:" + scene.substr(young ? 6 : 0);
        std::optional<gameplay::EntityKind> kind;
        for (int i = 1; i < gameplay::entity_kind_count; ++i)
            if (gameplay::entity_kind_name(static_cast<gameplay::EntityKind>(i)) == name) kind = static_cast<gameplay::EntityKind>(i);
        if (!kind) return "no such creature";
        Vec3 at{.5, -60, 2.5};
        footsteps::Gait gait(at, false);
        for (const auto& row : value.items()) {
            const auto& heard = row.items()[0].as_string();
            if (!heard.contains(".step") && !heard.contains(".shamble")) continue;
            if (!footsteps::audible(*kind)) return "heard " + heard;
            const auto number = [&](std::size_t i) { return row.items()[i].as_number(); };
            do at.x += .25; while (!gait.advance(at, false).due && at.x < 40);
            gait.stepped(*kind);
            const bool planks = std::floor(number(4)) == 2;
            const auto floor = footsteps::floor_at({number(2), number(3), number(4)}, true, false, [&](BlockPos p) {
                return p.y >= -60 ? gameplay::blocks::air() : planks ? wood : gameplay::blocks::stone();
            });
            const auto own = footsteps::tread(*kind, young, floor, protocol);
            const auto line = own.empty() ? "nothing" : std::format("{} {} {:.2f} {:.1f}", own[0].name, footsteps::hostile(*kind) ? 5 : 6,
                                                                    own[0].volume, own[0].pitch);
            const auto told = std::format("{} {} {:.2f} {:.1f}", heard, number(1), number(5), number(6));
            // A wither leaves the floor now and then.
            const double off = *kind == gameplay::EntityKind::wither ? 2 : .6;
            if (line != told || std::abs(at.x - number(2)) > off)
                return std::format("at {}: official {}, own {} at {}", number(2), told, line, at.x);
            // Follow the recorded place of a creature that was held up.
            at.x = number(2);
            ++compared;
        }
        return {};
    });
    require(compared > 700, "the recording has steps");
}

// The speed of a body before and after the tick in which it fell into the pool.
void splashes(const std::string& version) {
    using gameplay::EntityKind;
    int compared{};
    replay_probe("seen/splash", version, [&](const std::string& scene, const auth::Json& value) -> std::string {
        const auto near = [](float own, double told) { return std::abs(own - told) < 2e-4; };
        if (scene.starts_with("alice")) {
            // Her speed is the one that the server makes up for a falling player.
            for (const auto& row : value.items()) {
                const auto& heard = row.items()[1].as_string();
                const double volume = row.items()[6].as_number();
                if (row.items()[0].as_string() != "bob") return "she heard herself";
                if (heard == "entity.player.swim") {
                    if (!near(footsteps::swim_volume({0, -.005, 0}), volume)) return "swims with " + std::to_string(volume);
                    continue;
                }
                if (heard != (volume < .25 ? "entity.player.splash" : "entity.player.splash.high_speed")) return "other limit";
                double speed = 0;
                while (footsteps::splash_volume({0, speed, 0}) < volume - 2e-4) speed = (speed - .08) * .98;
                if (!near(footsteps::splash_volume({0, speed, 0}), volume)) return "volume " + std::to_string(volume);
                ++compared;
            }
            return {};
        }
        auto name = scene.starts_with("burning ") ? scene.substr(8) : scene;
        name = name.substr(0, name.find(' '));
        if (name == "oak_boat") name = "boat";
        if (name == "spectral_arrow") name = "arrow";
        if (name == "potion" || name == "splash_potion") name = "splash";
        std::optional<EntityKind> kind;
        for (int i = 1; i < gameplay::entity_kind_count; ++i) {
            const auto candidate = static_cast<EntityKind>(i);
            if (gameplay::entity_kind_name(candidate) == "minecraft:" + name) kind = candidate;
        }
        if (name == "boat") kind = EntityKind::boat;
        if (name == "splash") kind = EntityKind::splash;
        if (!kind) return value.items().empty() ? "" : "no such body";
        gameplay::Entity body(*kind);
        for (const auto& tick : value.items()) {
            const auto speed = [&](std::size_t i) {
                const auto& v = tick.items()[i].items();
                return Vec3{v[0].as_number(), v[1].as_number(), v[2].as_number()};
            };
            auto way = speed(1);
            body.velocity = speed(2);
            // These two flap against their fall.
            if (*kind == EntityKind::blaze || *kind == EntityKind::wither) way.y *= .6;
            // And these two paddle a little.
            const bool paddles = *kind == EntityKind::drowned || *kind == EntityKind::turtle;
            for (const auto& row : tick.items()[3].items()) {
                const auto& heard = row.items()[0].as_string();
                if (heard.ends_with("extinguish_fire")) continue; // traced by the simulation
                const double volume = row.items()[5].as_number();
                const bool swims = heard.ends_with("swim");
                // The splash comes before the wall of the pool stops the body.
                const auto own = (swims ? footsteps::swim(*kind, {body.velocity.x == 0 ? 0 : way.x, way.y, way.z})
                                        : footsteps::splash(body, way)).value_or(view::block_sounds::Heard{});
                const double group = *kind == EntityKind::item ? 8 : footsteps::hostile(*kind) ? 5 : 6;
                if (own.name != heard || !(near(own.volume, volume) || (paddles && std::abs(own.volume - volume) < .003)) || group != row.items()[1].as_number())
                    return std::format("official {} {}, own {} {}", heard, volume, own.name, own.volume);
                ++compared;
            }
        }
        return {};
    });
    require(compared > 100, "the recording has splashes");
}

// A creature is pushed through deep water, a quarter of a block in each tick.
void strokes(const std::string& version) {
    int compared{};
    replay_probe("seen/strokes", version, [&](const std::string& scene, const auth::Json& value) -> std::string {
        std::optional<gameplay::EntityKind> kind;
        for (int i = 1; i < gameplay::entity_kind_count; ++i)
            if (gameplay::entity_kind_name(static_cast<gameplay::EntityKind>(i)) == "minecraft:" + scene) kind = static_cast<gameplay::EntityKind>(i);
        if (!kind) return "no such creature";
        // The turns to the sides and the buoyancy of these are their own.
        const bool wild = *kind == gameplay::EntityKind::phantom || *kind == gameplay::EntityKind::ghast;
        Vec3 at{.5, -59, 2.5};
        footsteps::Gait gait(at, true);
        int heard{};
        for (const auto& row : value.items()) {
            const auto number = [&](std::size_t i) { return row.items()[i].as_number(); };
            if (!row.items()[0].as_string().ends_with(".swim")) continue;
            do at.x += .25; while (!gait.advance(at, true).due && at.x < 40);
            gait.stepped(*kind);
            const auto own = footsteps::swim(*kind, {.25, 0, 0});
            if (!own) return "heard " + row.items()[0].as_string();
            if (own->name != row.items()[0].as_string() || (footsteps::hostile(*kind) ? 5 : 6) != number(1) ||
                (!wild && std::abs(own->volume - number(5)) > .005) || std::abs(at.x - number(2)) > .6)
                return std::format("at {}: official {} {} {}, own {} {} at {}", number(2), row.items()[0].as_string(), number(1),
                                   number(5), own->name, own->volume, at.x);
            at.x = number(2);
            ++heard;
        }
        compared += heard;
        return !heard && footsteps::swim(*kind, {.25, 0, 0}) ? "the recording is silent" : "";
    });
    require(compared > 400, "the recording has swimmers");
}

// Creatures fall onto planks.
void landings(const std::string& version, int protocol) {
    int compared{};
    replay_probe("seen/landings", version, [&](const std::string& scene, const auth::Json& value) -> std::string {
        const auto end = scene.find(" falls ");
        std::optional<gameplay::EntityKind> kind;
        for (int i = 1; i < gameplay::entity_kind_count; ++i)
            if (gameplay::entity_kind_name(static_cast<gameplay::EntityKind>(i)) == "minecraft:" + scene.substr(0, end))
                kind = static_cast<gameplay::EntityKind>(i);
        if (!kind) return "no such creature";
        // What it fell before the move that ends on the ground.
        double fallen = 0;
        for (double speed = 0, height = std::stod(scene.substr(end + 7));;) {
            speed = (speed - .08) * .98;
            if (fallen - speed >= height) break;
            fallen -= speed;
        }
        std::int32_t dust{};
        std::set<std::string> heard;
        for (const auto& row : value.items()) {
            const auto& name = row.items()[0].as_string();
            if (name == "particles") dust = static_cast<std::int32_t>(row.items()[5].as_number());
            else if (name.ends_with("fall") || name.ends_with(".land")) heard.insert(name);
        }
        const gameplay::Entity body(*kind);
        const auto safe = gameplay::own_attribute(body, contracts::AttributeKey::safe_fall_distance, protocol).value_or(0);
        const auto own = footsteps::falls(*kind) ? footsteps::dust(fallen, safe, protocol) : 0;
        if (own != dust) return std::format("official {}, own {} after {}", dust, own, fallen);
        if ((footsteps::hoofed(*kind) && fallen > 1) != heard.contains("entity.horse.land")) return "hooves";
        compared += dust != 0;
        // Goats, cats and golems land unhurt and unheard.
        if (!heard.contains("block.wood.fall")) return {};
        const auto floor = footsteps::floor_fall(scenes::state_of(version, "oak_planks"), protocol);
        if (!floor || floor->name != "block.wood.fall" || std::abs(floor->volume - .5) > 1e-4 || std::abs(floor->pitch - .75) > 1e-4) return "the floor";
        const auto small = footsteps::fall(*kind, false), big = footsteps::fall(*kind, true);
        if (!small || !big) return heard.size() == 1 ? "" : "unheard";
        // The soft landing of frogs is known, but not by how much they are spared.
        if (*kind == gameplay::EntityKind::frog) return heard.contains(small->name) ? "" : "not soft";
        const auto share = gameplay::own_attribute(body, contracts::AttributeKey::fall_damage_multiplier, protocol).value_or(1);
        const auto& own_name = footsteps::heavy(fallen, std::stod(scene.substr(end + 7)) - fallen, safe, share, protocol) ? big->name : small->name;
        return heard.contains(own_name) ? "" : "official " + *heard.rbegin() + ", own " + own_name;
    });
    require(compared > 40, "the recording has landings");
}

CIRCUIT_TEST("creatures that land are seen and heard like in the recordings") {
    landings("1.21.4", 769);
    landings("1.21.8", 772);
}

CIRCUIT_TEST("creatures that swim are heard like in the recordings") {
    strokes("1.21.4");
    strokes("1.21.8");
}

CIRCUIT_TEST("bodies that fall into water are heard like in the recordings") {
    splashes("1.21.4");
    splashes("1.21.8");
}

CIRCUIT_TEST("creatures are heard like in the recordings, 1.21.4") { herd("1.21.4", 769); }
CIRCUIT_TEST("creatures are heard like in the recordings, 1.21.8") { herd("1.21.8", 772); }
CIRCUIT_TEST("steps sound like the floor of the recordings, 1.21.4") { replay("1.21.4", 769); }
CIRCUIT_TEST("steps sound like the floor of the recordings, 1.21.8") { replay("1.21.8", 772); }
} // namespace
} // namespace circuit::test
