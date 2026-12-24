// SPDX-License-Identifier: AGPL-3.0-only
#include "settlement_blocks.hpp"
#include "settlement_data.hpp"
#include "settlement_resident.hpp"
#include "igloo_resident.hpp"
#include "structure_bearing.hpp"
#include "structure_json.hpp"
#include "terrain_noise.hpp"
#include "feature_program.hpp"
#include <circuit/gameplay/population_traits.hpp>
#include <bit>
#include <circuit/gameplay/item_ids.hpp>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using gameplay::LevelRandom;
using gameplay::Entity;
using gameplay::EntityKind;
using Resident = SettlementSource::Resident;
using structure_json::bad;

void decorate_animal(Entity& actor, const VersionBundle& bundle, std::string_view biome, DimensionId level) {
    auto source = LevelRandom::from_state(actor.own_random);
    const double a = source.next_double();
    const double bonus = (a - source.next_double()) * .11485;
    const bool left = source.next_float() < .05f;
    if (actor.kind == EntityKind::cat || actor.kind == EntityKind::iron_golem) {
        auto& mob = actor.mob();
        if (!mob.follow_bonus) mob.follow_bonus = bonus;
        mob.left_handed = left;
    } else if (actor.kind == EntityKind::sheep || actor.kind == EntityKind::cow || actor.kind == EntityKind::pig) {
        auto traits = actor.animal_traits();
        if (!traits.follow_bonus) traits.follow_bonus = bonus;
        traits.left_handed = left;
        if (!actor.set_animal_traits(traits)) bad("unsupported settlement animal profile");
        const auto climate = bundle.protocol == 772 ? gameplay::animal::climate_variant(biome) :
                                                      AnimalVariant::temperate;
        if (actor.kind == EntityKind::sheep)
            actor.animal().wool_color = gameplay::animal::coat(source.next_int(gameplay::animal::coat_draws),climate);
        else actor.animal().variant = climate;
    } else if (actor.kind == EntityKind::allay || actor.kind == EntityKind::hoglin ||
               actor.kind == EntityKind::piglin || actor.kind == EntityKind::piglin_brute) {
        auto& mob = actor.mob();
        auto& behavior = mob.edit_equipped();
        auto& equipment = behavior.profile;
        auto& attributes = equipment.attributes;
        const auto expose = [&](GearAttribute which) {
            if (std::ranges::find(attributes,which) != attributes.end()) return;
            if (which == GearAttribute::follow && bundle.protocol == 769) attributes.insert(attributes.begin(),which);
            else attributes.push_back(which);
        };
        if (!mob.follow_bonus) mob.follow_bonus = bonus;
        mob.left_handed = left;
        mob.persistent = true;
        namespace items = gameplay::items;
        const auto give = [&](GearSlot slot, std::uint16_t what) {
            if (!equipment.at(slot).empty()) return;
            equipment.at(slot) = {what,1};
            equipment.drop[std::to_underlying(slot)] = .085f;
        };
        if (actor.kind == EntityKind::piglin_brute) {
            auto& n = std::get<NetherData>(equipment.data);
            n.home = VillageSite{level,block_of(actor.position)};
            give(GearSlot::mainhand,items::golden_axe);
        } else if (actor.kind == EntityKind::piglin) {
            behavior.hunting_delay = static_cast<std::uint16_t>(600+source.next_int(1801));
            if (!equipment.young()) {
                // The choice of weapon belongs to the selected template.
                // Armor is rolled independently for each unoccupied slot.
                if (source.next_float() < .1f) give(GearSlot::head,items::golden_helmet);
                if (source.next_float() < .1f) give(GearSlot::chest,items::golden_chestplate);
                if (source.next_float() < .1f) give(GearSlot::legs,items::golden_leggings);
                if (source.next_float() < .1f) give(GearSlot::feet,items::golden_boots);
            }
        } else if (actor.kind == EntityKind::hoglin) {
            if (!equipment.age && source.next_float() < .2f) equipment.age = -24000;
            if (equipment.young()) expose(GearAttribute::damage);
        }
        expose(GearAttribute::follow);
    } else return;
    actor.own_random = source.state();
}

Entity create(const VersionBundle& bundle, const Resident& record, Vec3 feet, unsigned turn,
              LevelRandom& random, std::string_view biome, DimensionId level) {
    const auto& key = record.data.find("id")->text();
    const bool village = key == "minecraft:villager" || key == "minecraft:zombie_villager";
    const auto yaw = bearing(record.yaw,turn);
    auto actor = village ?
        village_resident(record.data,feet,yaw,random,bundle,
            villager_types[static_cast<unsigned>(gameplay::detail::village_type(biome))]) :
        settlement_resident(record.data,feet,yaw,random,bundle);
    // An animal that walks and breeds is admitted by its activity.
    if (!actor || (!actor->has_active_kind(portal_rules) && !actor->has_breeding_activity()) || !actor->matches_kind() || !actor->seeded ||
        actor->id.value || actor->uuid != entity::Uuid{} || actor->position != feet || actor->tick_count ||
        actor->returns || actor->last_tick) bad("unsupported settlement resident " + key);
    if (!village) decorate_animal(*actor,bundle,biome,level);
    if (gameplay::entity_payload_fault(*actor) || !actor->supports_animal_variant(bundle))
        bad("invalid settlement resident " + key);
    return std::move(*actor);
}
} // namespace

void check_settlement_population(const VersionBundle& bundle, const SettlementElement::Part& part) {
    LevelRandom random(0);
    const Vec3 probe{.5,bundle.world.min_y + bundle.world.height / 2 + .25,.5};
    for (const auto& body : part.source->residents)
        for (unsigned n = 0; n < 4; ++n) (void)create(bundle,body,probe,n,random,"minecraft:plains",DimensionId::overworld);
}

void populate_settlement(const VersionBundle& version, features::Window& window,
                         const SettlementSlice& slice, const SettlementElement::Part& part, unsigned index,
                         DimensionId level, unsigned stage) {
    const auto& piece = slice.piece;
    const auto quarter = static_cast<unsigned>(piece.rotation);
    if (quarter >= 4) bad("invalid settlement rotation");
    const auto origin = piece.origin;
    namespace draw = gameplay::decoration;
    auto owner = draw::stream(window.plan.seed,window.plan.factors,slice.owner.x,slice.owner.z,stage,slice.ordinal);
    const auto key = draw::long_word(owner);
    unsigned sequence{};
    for (const auto& body : part.source->residents) {
        // The integer marker chooses the source. The transformed point,
        // which can lie one cell beyond it, chooses the receiving column.
        const auto seed = key ^ terrain_position_seed(slice.section,index,sequence++);
        auto marker = body.marker;
        auto point = body.feet;
        for (unsigned i = 0; i < quarter; ++i) {
            marker = {-marker.z,marker.y,marker.x};
            point = {1. - point.z,point.y,point.x};
        }
        marker = {origin.x + marker.x,origin.y + marker.y,origin.z + marker.z};
        if (chunk_of(marker) != window.source) continue;
        const Vec3 feet{origin.x + point.x,origin.y + point.y,origin.z + point.z};
        if (!within_border(feet) || !version.shape(level).contains_position_y(feet.y) ||
            !window.inside(block_of(feet))) bad("settlement resident outside terrain");
        std::string_view biome{"minecraft:plains"};
        if (window.plan.biomes.field) {
            const auto palette = window.plan.biomes.field->palette();
            const auto id = window.biome(block_of(feet));
            if (id >= palette.size()) bad("unresolved settlement biome");
            biome = palette[id];
        }
        LevelRandom random(std::bit_cast<std::int64_t>(seed));
        window.resident(create(version,body,feet,quarter,random,biome,level));
    }
}

void settlement_birth(Entity& actor, std::int64_t day_time) {
    if (actor.kind != EntityKind::cat) return;
    auto random = LevelRandom::from_state(actor.own_random);
    const auto count = gameplay::detail::moon_brightness(day_time) == 1.f ? 11 : 10;
    actor.mob().edit_cat().profile.variant = static_cast<CatVariant>(random.next_int(count));
    actor.own_random = random.state();
}
} // namespace circuit::server::jigsaw
