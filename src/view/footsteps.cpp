// SPDX-License-Identifier: AGPL-3.0-only
#include "footsteps.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/survival.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <utility>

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

Gait::Turn Gait::advance(Vec3 at, bool wet) noexcept {
    Turn turn{{at.x - at_.x, at.y - at_.y, at.z - at_.z}, wet};
    at_ = at;
    const auto way = std::hypot(turn.way.x, turn.way.z);
    const bool entered = wet && !wet_;
    wet_ = wet;
    // Nobody goes that far in a tick. It was carried off.
    if (way > 4 || std::abs(turn.way.y) > 4) return turn;
    turn.entered = entered;
    way_ += .6f * static_cast<float>(way);
    turn.due = way > 0 && way_ > next_;
    return turn;
}

bool wet(Vec3 feet, const std::function<gameplay::BlockState(BlockPos)>& read) {
    const auto at = contracts::block_of(feet);
    const auto inside = read(at);
    return inside.is(gameplay::BlockType::water) &&
           feet.y + .001 < at.y + double(gameplay::fluid_height(inside, read(at.relative(Direction::up))));
}

namespace {
float volume_of(Vec3 speed, float factor) noexcept {
    return std::min(1.f, factor * static_cast<float>(std::sqrt(.2 * speed.x * speed.x + speed.y * speed.y + .2 * speed.z * speed.z)));
}
} // namespace

float splash_volume(Vec3 speed) noexcept { return volume_of(speed, .2f); }
float swim_volume(Vec3 speed) noexcept { return volume_of(speed, .35f); }

float water_pitch(std::uint64_t seed) noexcept {
    const auto unit = [](std::uint64_t bits) { return static_cast<float>(bits & 0xffffff) / 0x1p24f; };
    return 1 + (unit(seed) - unit(seed >> 32)) * .4f;
}

std::optional<block_sounds::Heard> swim(gameplay::EntityKind kind, Vec3 way) {
    using enum gameplay::EntityKind;
    std::string_view name = hostile(kind) ? "hostile" : "generic";
    auto volume = swim_volume(way);
    switch (kind) {
    case bat: case breeze: case guardian: case elder_guardian: case endermite: case silverfish: case squid: case glow_squid:
    case shulker: case vex: case gameplay::EntityKind::ender_dragon:
        return {};
    case slime: case magma_cube: case ghast: case phantom: name = "generic"; break;
    case cod: case salmon: case tropical_fish: case pufferfish: case tadpole: name = "fish"; break;
    case axolotl: name = "axolotl"; break;
    case dolphin: name = "dolphin"; break;
    case drowned: name = "drowned"; break;
    case turtle: name = "turtle"; volume *= 1.5f; break;
    case skeleton_horse: name = "skeleton_horse"; volume = .1f; break;
    default: break;
    }
    return block_sounds::Heard{std::format("entity.{}.swim", name), volume, 1};
}

std::optional<block_sounds::Heard> splash(const gameplay::Entity& e, Vec3 way) {
    using enum gameplay::EntityKind;
    const auto heard = [](std::string_view name, Vec3 speed) {
        return block_sounds::Heard{std::format("entity.{}.splash", name), splash_volume(speed), 1};
    };
    switch (e.kind) {
    case item: case arrow: case trident: case snowball: case egg: case ender_pearl: case gameplay::EntityKind::splash:
    case experience_bottle: case minecart:
        return heard("generic", e.velocity);
    case boat: return heard("generic", way);
    case axolotl: return heard("axolotl", way);
    case dolphin: return heard("dolphin", way);
    case slime: case magma_cube: return heard("generic", way);
    case ghast: case phantom: return {}; // none fell in
    default: break;
    }
    if (!moving(e)) return {};
    return heard(hostile(e.kind) ? "hostile" : "generic", way);
}

double Gait::land(const gameplay::Entity& e) noexcept {
    const bool landed = e.on_ground && !grounded_;
    grounded_ = e.on_ground;
    const auto before = std::exchange(fallen_, e.fall_distance);
    return landed ? before : 0;
}

std::int32_t dust(double fallen, double safe, std::int32_t protocol) noexcept {
    const auto beyond = protocol == 769 ? std::ceil(fallen - safe) : std::floor(fallen - safe);
    return beyond < 1 ? 0 : static_cast<std::int32_t>(std::min(30 + 10 * beyond, 375.));
}

bool heavy(double fallen, double last, double safe, double share, std::int32_t protocol) noexcept {
    return (protocol == 769 ? std::ceil((fallen - safe) * share) : std::floor((fallen + last - safe) * share)) > 4;
}

bool falls(gameplay::EntityKind kind) noexcept {
    using enum gameplay::EntityKind;
    switch (kind) {
    case parrot: case bee: case allay: case blaze: case bat: case vex: case ghast: case happy_ghast: case phantom: case wither:
    case chicken: case ender_dragon:
        return false;
    default: return true;
    }
}

bool hoofed(gameplay::EntityKind kind) noexcept {
    using enum gameplay::EntityKind;
    return kind == horse || kind == donkey || kind == mule || kind == skeleton_horse || kind == zombie_horse || kind == camel;
}

std::optional<block_sounds::Heard> fall(gameplay::EntityKind kind, bool big) {
    using enum gameplay::EntityKind;
    if (kind == llama || kind == trader_llama) return {};
    if (hoofed(kind)) return block_sounds::Heard{"entity.horse.land", .4f, 1};
    if (kind == armor_stand) return block_sounds::Heard{"entity.armor_stand.fall", 1, 1};
    const bool monster = hostile(kind) && kind != slime && kind != magma_cube && kind != hoglin;
    return block_sounds::Heard{std::format("entity.{}.{}_fall", monster ? "hostile" : "generic", big ? "big" : "small"), 1, 1};
}

std::optional<block_sounds::Heard> floor_fall(gameplay::BlockState block, std::int32_t protocol) {
    auto sound = step(block, protocol);
    if (!sound) return {};
    // Steps use 0.15 v and p of a block, falls 0.5 v and 0.75 p.
    sound->name.replace(sound->name.rfind('.'), sound->name.npos, ".fall");
    sound->volume *= .5f / .15f;
    sound->pitch *= .75f;
    return sound;
}

void Gait::stepped(gameplay::EntityKind kind) noexcept {
    using enum gameplay::EntityKind;
    next_ = kind == strider ? way_ + .6f : kind == warden ? way_ + .55f : kind == turtle ? way_ + .15f : std::floor(way_) + 1;
    // Keep the exactness of short steps on a long way.
    if (way_ >= 4096) {
        way_ -= 4096;
        next_ -= 4096;
    }
}

bool moving(const gameplay::Entity& e) noexcept {
    using enum gameplay::EntityKind;
    switch (e.kind) {
    case item: case arrow: case trident: case snowball: case egg: case ender_pearl: case gameplay::EntityKind::splash:
    case experience_bottle: case minecart: case boat: case armor_stand: case endermite:
        return true;
    case ender_dragon: case vex: return false;
    default: return e.waypoint_source();
    }
}

bool audible(gameplay::EntityKind kind) noexcept {
    using enum gameplay::EntityKind;
    switch (kind) {
    case chicken: case cow: case sheep: case pig: case zombie: case drowned: case skeleton: case stray: case bogged:
    case zombified_piglin: case creeper: case spider: case cave_spider: case iron_golem: case slime: case magma_cube: case husk:
    case wither_skeleton: case enderman: case warden: case blaze: case ghast: case witch: case cat: case villager:
    case zombie_villager: case horse: case armor_stand: case hoglin: case piglin: case piglin_brute: case zoglin: case strider:
    case donkey: case mule: case skeleton_horse: case zombie_horse: case llama: case trader_llama: case pillager: case vindicator:
    case evoker: case ravager: case illusioner: case wither: case snow_golem: case phantom: case parrot: case wolf: case ocelot:
    case turtle: case dolphin: case axolotl: case frog: case armadillo: case goat: case panda: case fox: case rabbit:
    case polar_bear: case mooshroom: case sniffer: case wandering_trader: case giant: case creaking:
        return true;
    default: return false;
    }
}

bool hostile(gameplay::EntityKind kind) noexcept {
    using enum gameplay::EntityKind;
    switch (kind) {
    case zombie: case drowned: case skeleton: case stray: case bogged: case zombified_piglin: case creeper: case spider:
    case cave_spider: case slime: case magma_cube: case husk: case wither_skeleton: case enderman: case warden: case blaze:
    case ghast: case witch: case zombie_villager: case hoglin: case piglin: case piglin_brute: case zoglin: case pillager:
    case vindicator: case evoker: case ravager: case illusioner: case wither: case phantom: case giant: case creaking:
    case guardian: case elder_guardian: case silverfish: case endermite: case breeze: case vex: case shulker:
        return true;
    default: return false;
    }
}

std::vector<block_sounds::Heard> tread(gameplay::EntityKind kind, bool young, const Floor& floor, std::int32_t protocol) {
    using enum gameplay::EntityKind;
    const auto voice = [](std::string_view name, float volume = .15f) {
        return std::vector<block_sounds::Heard>{{std::string(name), volume, 1}};
    };
    switch (kind) {
    case armadillo: case bogged: case chicken: case cow: case creaking: case drowned: case frog: case goat: case hoglin: case husk:
    case llama: case panda: case parrot: case pig: case piglin: case piglin_brute: case polar_bear: case ravager: case sheep:
    case skeleton: case sniffer: case spider: case stray: case wither_skeleton: case wolf: case zoglin: case zombie:
    case zombie_villager:
        return voice(std::format("entity.{}.step", gameplay::entity_kind_name(kind).substr(std::string_view("minecraft:").size())));
    case cave_spider: return voice("entity.spider.step");
    case mooshroom: return voice("entity.cow.step");
    case trader_llama: return voice("entity.llama.step");
    case zombified_piglin: return voice("entity.zombie.step");
    case iron_golem: return voice("entity.iron_golem.step", 1);
    case strider: return voice("entity.strider.step", 1);
    case warden: return voice("entity.warden.step", 10);
    case turtle: return voice(young ? "entity.turtle.shamble_baby" : "entity.turtle.shamble");
    case zombie_horse: return voice("entity.horse.step");
    case horse: case donkey: case mule: case skeleton_horse: {
        const auto ground = step(floor.below, protocol);
        return voice(ground && ground->name == "block.wood.step" ? "entity.horse.step_wood" : "entity.horse.step");
    }
    default: return steps(floor, protocol);
    }
}
} // namespace circuit::view::footsteps
