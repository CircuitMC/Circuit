// SPDX-License-Identifier: AGPL-3.0-only
#include "footsteps.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/physics.hpp>
#include <algorithm>
#include <array>

namespace circuit::view::footsteps {
using contracts::BlockPos;
using contracts::Direction;
using contracts::Vec3;
namespace {
std::string_view name_of(gameplay::BlockState s) {
    const auto state = gameplay::physics::registry_state_of(s);
    const auto block = state ? gameplay::registry::block_of(*state) : std::nullopt;
    return block ? gameplay::registry::game_name(*block) : std::string_view{};
}

// The tags inside_step_sound_blocks and combination_step_sound_blocks of
// the vanilla data packs of both releases.
bool replaces(std::string_view block) {
    static constexpr std::array names{"powder_snow", "sculk_vein", "glow_lichen", "lily_pad", "small_amethyst_bud",
                                      "pink_petals", "wildflowers", "leaf_litter"};
    return std::ranges::contains(names, block);
}
bool covers(std::string_view block) {
    static constexpr std::array names{"moss_carpet", "pale_moss_carpet", "snow", "nether_sprouts", "warped_roots", "crimson_roots",
                                      "resin_clump"};
    return block.ends_with("_carpet") || std::ranges::contains(names, block);
}

// Heard from under water or under a carpet.
block_sounds::Heard muffled(block_sounds::Heard sound) {
    sound.volume /= 3;
    sound.pitch *= .8f;
    return sound;
}

bool climbable(gameplay::BlockState block) {
    static constexpr std::array names{"ladder", "vine", "scaffolding", "weeping_vines", "weeping_vines_plant", "twisting_vines",
                                      "twisting_vines_plant", "cave_vines", "cave_vines_plant"};
    return std::ranges::contains(names, name_of(block));
}

// A body stands higher than the cell of these.
bool tall(gameplay::BlockState block) {
    const auto name = name_of(block);
    return name.ends_with("_fence") || name.ends_with("_wall") || name.ends_with("_fence_gate");
}
} // namespace

std::optional<block_sounds::Heard> step(gameplay::BlockState block, std::int32_t protocol) {
    const auto name = name_of(block);
    if (name == "powder_snow") return block_sounds::Heard{"block.powder_snow.step", .15f, 1};
    auto sound = block_sounds::placed(block, protocol);
    if (!sound) return {};
    // Placing plays the volume v of a block as (v + 1) / 2 and its pitch p
    // as 0.8 p. Steps use 0.15 v and p.
    const auto end = sound->name.rfind('.');
    sound->name.replace(end, sound->name.npos, ".step");
    sound->volume = (2 * sound->volume - 1) * .15f;
    sound->pitch /= .8f;
    return sound;
}

std::vector<block_sounds::Heard> steps(const Floor& floor, std::int32_t protocol) {
    std::vector<block_sounds::Heard> result;
    const auto add = [&](gameplay::BlockState block, bool quiet) {
        if (auto sound = step(block, protocol)) result.push_back(quiet ? muffled(std::move(*sound)) : std::move(*sound));
    };
    const auto inside = name_of(floor.inside);
    if (floor.climbing) add(floor.inside, false);
    else if (floor.wet) add(floor.below, true);
    else if (!floor.same && covers(inside)) {
        add(floor.inside, false);
        add(floor.below, true);
    } else add(!floor.same && replaces(inside) ? floor.inside : floor.below, false);
    return result;
}

Floor floor_at(Vec3 feet, bool grounded, bool wet, const std::function<gameplay::BlockState(BlockPos)>& read) {
    const auto at = contracts::block_of(feet);
    auto under = contracts::block_of({feet.x, feet.y - .2, feet.z});
    Floor result{read(at), read(under), at == under, wet};
    result.climbing = !grounded && climbable(result.inside);
    if (result.below.is_air()) {
        under = under.relative(Direction::down);
        if (const auto post = read(under); tall(post)) result.below = post;
    }
    return result;
}
} // namespace circuit::view::footsteps
