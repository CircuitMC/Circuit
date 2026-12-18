// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/gameplay/cow_group.hpp"
#include "../support/check.hpp"
#include <array>
#include <limits>

namespace {
using namespace circuit::contracts;
using namespace circuit::gameplay::animal;
using circuit::gameplay::physics::Aabb;
using circuit::test::require;

GroundView ground() {
    return {{-64, 384}, [](ChunkPos) { return true; }, [](BlockPos p) {
        return p.y < -56 ? GroundCell::solid : GroundCell::open;
    }};
}
SpawnSite site(double x, int age = 0, AnimalSpecies kind = AnimalSpecies::cow) {
    return {kind, age, {x, -56, .5}};
}

CIRCUIT_TEST("group placement uses full footprints and never reads a missing neighbor") {
    auto world = ground();
    world.available = [](ChunkPos p) { return p.x < 0; };
    world.read = [read = world.read](BlockPos p) {
        require(p.x < 0, "no read across absent seam");
        return read(p);
    };
    const std::array sites{site(-.25), site(-.25, -1), site(.5)};
    require(check_ground_group(world, sites) ==
                std::vector{SiteStatus::unavailable, SiteStatus::clear, SiteStatus::unavailable},
            "a calf can stand wholly within the loaded column");
    world = ground();
    world.read = [read = world.read](BlockPos p) {
        return p.x == 0 && p.y == -57 ? GroundCell::open : read(p);
    };
    require(check_ground_group(world, sites) ==
                std::vector{SiteStatus::unsupported, SiteStatus::clear, SiteStatus::unsupported},
            "the entire footprint must be supported");
}

CIRCUIT_TEST("group placement reserves only compatible bodies in the supplied order") {
    auto world = ground();
    world.read = [read = world.read](BlockPos p) {
        return p.y == -55 && p.x == 0 ? GroundCell::solid : read(p);
    };
    std::array sites{site(.5), site(.5, -1), site(.5, 0, AnimalSpecies::chicken), site(1.5, 0, AnimalSpecies::sheep)};
    const std::array occupied{Aabb{1.5, -56, 0, 2.5, -55, 1}};
    require(check_ground_group(world, sites, occupied) ==
                std::vector{SiteStatus::blocked, SiteStatus::clear, SiteStatus::occupied, SiteStatus::occupied},
            "ceiling and existing occupants block separate placements");
    std::swap(sites[1], sites[2]);
    require(check_ground_group(world, sites) ==
                std::vector{SiteStatus::blocked, SiteStatus::clear, SiteStatus::occupied, SiteStatus::clear},
            "the first accepted body reserves space");
    const std::array touching{Aabb{1.5 + .9F / 2, -56, 0, 3, -55, 1}};
    require(check_ground_group(world, std::array{sites.back()}, touching).front() == SiteStatus::clear,
            "touching faces are allowed");
}

CIRCUIT_TEST("group placement excludes unsupported terrain and malformed inputs before narrowing") {
    auto map = ground();
    map.read = [read = map.read](BlockPos p) {
        if (p.x == 0) return GroundCell::unknown;
        if (p.x == 1 && p.y == -56) return GroundCell::barrier;
        return read(p);
    };
    auto outside = site(-world_border);
    auto fractional = site(.5);
    fractional.feet.y = -56.125;
    const std::array sites{site(.5), site(1.5), site(std::numeric_limits<double>::quiet_NaN()),
                           site(.5, 0, static_cast<AnimalSpecies>(0)), outside, fractional};
    require(check_ground_group(map, sites) ==
                std::vector{SiteStatus::unavailable, SiteStatus::blocked, SiteStatus::invalid,
                            SiteStatus::invalid, SiteStatus::invalid, SiteStatus::invalid},
            "unsafe candidates fail independently");
    const std::array bad{Aabb{1, 0, 0, 0, 1, 1}};
    require(check_ground_group(map, std::array{site(3.5)}, bad).front() == SiteStatus::invalid, "bad occupancy");
}
} // namespace
