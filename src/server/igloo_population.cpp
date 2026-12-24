// SPDX-License-Identifier: AGPL-3.0-only
#include "igloo_population.hpp"
#include "structure_json.hpp"
#include "structure_resource.hpp"
#include <circuit/gameplay/decoration_random.hpp>
#include <bit>
#include "structure_bearing.hpp"

namespace circuit::server::jigsaw {
using namespace contracts;
using structure_json::bad;
using template_nbt::Tag;
using template_nbt::TagType;

struct IglooPopulation {
    struct Resident {
        Tag body;
        BlockPos cell;
        Vec3 offset;
        float yaw;
    };
    std::vector<Resident> occupants;
    IglooFactory create;
};

namespace {
gameplay::Entity make(const VersionBundle& version, const IglooPopulation& group,
                      const IglooPopulation::Resident& resident, Vec3 feet, unsigned quarter,
                      gameplay::LevelRandom& random) {
    auto actor = group.create(resident.body, feet, bearing(resident.yaw,quarter), random, version);
    if (!actor || actor->id.value || actor->uuid != entity::Uuid{} || actor->position != feet ||
        actor->tick_count || actor->returns || actor->last_tick || gameplay::entity_payload_fault(*actor))
        bad("invalid igloo resident state");
    return std::move(*actor);
}
} // namespace

std::shared_ptr<const IglooPopulation> read_igloo_population(
    const VersionBundle& version, const Tag& entities, BlockPos size, IglooFactory factory) {
    if (!template_nbt::list_of(&entities, TagType::compound)) bad("invalid igloo resident list");
    if (entities.items().empty()) return {};
    if (!factory) bad("igloo residents are unavailable for this ruleset");
    if (size != BlockPos{7,6,9} || entities.items().size() > 2) bad("unsupported igloo resident count or section");
    auto group = std::make_shared<IglooPopulation>();
    group->create = factory;
    bool villager{}, zombie{};
    for (const auto& value : entities.items()) {
        if (!template_nbt::fields(value, {"pos","blockPos","nbt"})) bad("unsupported igloo resident fields");
        const auto cell = template_nbt::coordinates(value.find("blockPos"));
        const auto* pos = value.find("pos");
        const auto* body = value.find("nbt");
        if (!cell || !template_nbt::inside(*cell,size) || !template_nbt::list_of(pos,TagType::double_) ||
            pos->items().size() != 3 || !body || body->type() != TagType::compound)
            bad("invalid igloo resident position or body");
        const auto* id = body->find("id");
        if (!id || id->type() != TagType::string) bad("missing igloo resident type");
        if (id->text() == "minecraft:villager" && !villager) villager = true;
        else if (id->text() == "minecraft:zombie_villager" && !zombie) zombie = true;
        else bad("unknown or duplicate igloo resident type");
        const auto* facing = body->find("Rotation");
        if (!template_nbt::list_of(facing,TagType::float_) || facing->items().size() != 2 ||
            !std::isfinite(facing->items().front().real()) || !std::isfinite(facing->items().back().real()) ||
            std::abs(facing->items().back().real()) > 90) bad("invalid igloo resident rotation");
        const auto& v = pos->items();
        const Vec3 offset{v[0].real()-cell->x, v[1].real()-cell->y, v[2].real()-cell->z};
        // A point exactly on a horizontal cell edge can rotate into an
        // adjacent column while the integer ownership marker stays behind.
        if (!(offset.x > 0 && offset.x < 1 && offset.y >= 0 && offset.y < 1 && offset.z > 0 && offset.z < 1))
            bad("igloo resident outside its marked cell");
        auto& entry = group->occupants.emplace_back(*body, *cell, offset,
            static_cast<float>(facing->items().front().real()));
        gameplay::LevelRandom local(0);
        for (unsigned turn = 0; turn < 4; ++turn)
            (void)make(version, *group, entry, {.5,64.,.5}, turn, local);
    }
    return group;
}

void igloo_actors(const VersionBundle& version, std::uint64_t seed, ChunkPos target, const ShipSlices& slices,
                  std::vector<gameplay::Entity>& out) {
    namespace draw = gameplay::decoration;
    for (const auto& slice : slices) {
        const auto& piece = slice.piece;
        if (piece.element->igloo != IglooPart::cellar || !piece.element->hull->residents) continue;
        const auto& group = *piece.element->hull->residents;
        const auto turn = static_cast<unsigned>(piece.rotation);
        if (turn >= 4) bad("invalid igloo rotation");
        // Derive a per-template stream from the owner, even when decorating
        // its neighbour first. A resident never advances the chest stream.
        auto source = draw::stream(seed, draw::weights(seed), slice.owner.x, slice.owner.z, 4, slice.ordinal);
        for (const auto& resident : group.occupants) {
            gameplay::LevelRandom local(std::bit_cast<std::int64_t>(draw::long_word(source)));
            const auto cell = igloo_cell(piece,resident.cell);
            if (!piece.box.contains(cell)) bad("igloo resident outside settled bounds");
            if (chunk_of(cell) != target) continue;
            double x = resident.offset.x, z = resident.offset.z;
            for (unsigned n = 0; n < turn; ++n) {
                const auto old = x;
                x = 1-z;
                z = old;
            }
            const Vec3 feet{cell.x+x,cell.y+resident.offset.y,cell.z+z};
            if (!within_border(feet) || !version.world.contains_position_y(feet.y) || block_of(feet) != cell)
                bad("unrepresentable igloo resident position");
            out.push_back(make(version, group, resident, feet, turn, local));
        }
    }
}
} // namespace circuit::server::jigsaw
