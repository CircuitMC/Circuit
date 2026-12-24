// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/scenario.hpp"
#include "../support/igloo_pack.hpp"
#include "../support/resident_template.hpp"
#include "../../src/server/igloo_population.hpp"
#include <limits>

namespace circuit::test {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
namespace shapes = server::jigsaw;
constexpr BlockPos cellar_size{7,6,9};

// A test callback records the requested bearing in an existing typed
// payload. These records are never inserted in the simulation.
std::optional<Entity> angle_probe(const Tag& body, Vec3 feet, float yaw, LevelRandom& random,
                                  const VersionBundle&) {
    if (body.find("reject")) return {};
    Entity actor{EntityKind::minecart};
    actor.minecart().yaw = yaw;
    actor.position = feet;
    actor.velocity.y = random.next_double();
    return actor;
}

Tag specimen(float yaw, double x = 5.25, bool reject = false) {
    auto entry = Tag::compound();
    auto& point = entry.set("pos",Tag::list(TagType::double_));
    for (double value : {x,1.125,.375}) point.push(Tag::double_(value));
    entry.set("blockPos",ship_sample::coordinates(5,1,0));
    auto& body = entry.set("nbt",Tag::compound());
    body.set("id",Tag::string("minecraft:villager"));
    if (reject) body.set("reject",Tag::boolean(true));
    auto& rotation = body.set("Rotation",Tag::list(TagType::float_));
    rotation.push(Tag::float_(yaw));
    rotation.push(Tag::float_(-5.f));
    return entry;
}

CIRCUIT_TEST("igloo templates assign each rotated point to one column with its own signed bearing") {
    using Rotation = server::TemplateRotation;
    constexpr std::array<Vec3,4> positions{{{5.25,13.125,-1.625},{10.625,13.125,7.25},
                                          {1.75,13.125,12.625},{-3.625,13.125,3.75}}};
    constexpr std::array<float,4> inputs{70.f,355.f,-350.25f,180.f};
    constexpr float angles[][4]{{70,160,250,340},{-5,-275,-185,-95},
                                 {9.75f,99.75f,189.75f,279.75f},{-180,-90,0,-270}};
    for (auto id : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id,portal_rules);
        for (unsigned i = 0; i < inputs.size(); ++i) {
            auto entries = Tag::list(TagType::compound);
            entries.push(specimen(inputs[i]));
            auto hull = std::make_shared<shapes::Hull>();
            hull->size = cellar_size;
            hull->residents = shapes::read_igloo_population(bundle,entries,cellar_size,angle_probe);
            shapes::Entry item;
            item.hull = hull;
            item.igloo = shapes::IglooPart::cellar;
            for (unsigned turn = 0; turn < 4; ++turn) {
                shapes::Piece part{&item,static_cast<Rotation>(turn),{0,69,-2},{{-8,12,-8},{16,17,16}},{}};
                const shapes::ShipSlices slices{{"lab:frame",2,part,0,{},{},0}};
                std::vector<Entity> forward, reverse;
                const std::array<ChunkPos,3> columns{{{-1,0},{0,0},{0,-1}}};
                for (auto key : columns) shapes::igloo_actors(bundle,549,key,slices,forward);
                for (auto it = columns.rbegin(); it != columns.rend(); ++it)
                    shapes::igloo_actors(bundle,549,*it,slices,reverse);
                require(forward.size() == 1 && forward == reverse && forward.front().position == positions[turn] &&
                        forward.front().minecart().yaw == angles[i][turn], "same feet, direction and stream in both orders");
            }
        }
    }
}

CIRCUIT_TEST("the igloo factory retains a worker and its patient across reverse column requests") {
    for (const auto release : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(release,portal_rules);
        auto entries = Tag::list(TagType::compound);
        entries.push(resident_sample::entry(false, true, 2, 1));
        entries.push(resident_sample::entry(true, true, 4, 5));
        auto hull = std::make_shared<shapes::Hull>();
        hull->size = cellar_size;
        hull->residents = shapes::read_igloo_population(bundle, entries, cellar_size, server::igloo_factory);
        shapes::Entry item;
        item.hull = hull;
        item.igloo = shapes::IglooPart::cellar;
        for (unsigned turn = 0; turn < 4; ++turn) {
            shapes::Piece piece{&item, static_cast<server::TemplateRotation>(turn), {0,69,-2},
                                {{-8,12,-8},{16,17,16}},{}};
            const shapes::ShipSlices slices{{"lab:frame",2,piece,0,{},{},0}};
            const std::array<ChunkPos,4> owners{{{-1,-1},{-1,0},{0,-1},{0,0}}};
            std::vector<Entity> a,b;
            for (auto p : owners) shapes::igloo_actors(bundle, 549, p, slices, a);
            for (auto p = owners.rbegin(); p != owners.rend(); ++p) shapes::igloo_actors(bundle, 549, *p, slices, b);
            std::ranges::sort(a, {}, &Entity::kind);
            std::ranges::sort(b, {}, &Entity::kind);
            require(a.size() == 2 && a == b && a[0].kind == EntityKind::villager &&
                    a[1].kind == EntityKind::zombie_villager && a[0].resident().profile.offers.size() == 1 &&
                    a[0].resident().profile.data.type == VillagerType::snow &&
                    a[1].zombie().persistent && a[1].resident().curing == -1 &&
                    a[0].has_active_kind(portal_rules) && a[1].has_active_kind(portal_rules),
                    "one deterministic initial body for each cellar occupant");
        }
    }
}
CIRCUIT_TEST("invalid igloo residents stop template admission before any column is generated") {
    for (auto id : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id,portal_rules);
        const auto rejects = [&](Tag entry, server::IglooFactory factory, bool repeat = false) {
            auto entries = Tag::list(TagType::compound);
            entries.push(entry);
            if (repeat) entries.push(std::move(entry));
            try { (void)shapes::read_igloo_population(bundle,entries,cellar_size,factory); }
            catch (const std::invalid_argument&) { return true; }
            return false;
        };
        require(!shapes::read_igloo_population(bundle,Tag::list(TagType::end),cellar_size,nullptr) &&
                rejects(specimen(0),nullptr), "empty templates may load without an actor factory");
        require(rejects(specimen(0),angle_probe,true) && rejects(specimen(0,5.25,true),angle_probe) &&
                rejects(specimen(0,6.25),angle_probe) && rejects(specimen(0,5),angle_probe) &&
                rejects(specimen(std::numeric_limits<float>::infinity()),angle_probe) &&
                rejects(specimen(0,std::numeric_limits<double>::quiet_NaN()),angle_probe),
                "duplicates, rejected payloads and invalid ownership or facing are not ignored");
    }
}
} // namespace
} // namespace circuit::test
