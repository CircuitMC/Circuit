// SPDX-License-Identifier: AGPL-3.0-only
// Attributes of one creature: bases and modifiers of commands and data packs, and the health that they allow.
#include "saved_world.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/creature_attributes.hpp>
#include <circuit/server/anvil.hpp>

namespace {
using namespace circuit::test;
namespace anvil = circuit::server::anvil;
namespace fixture = circuit::test::column_fixture;
namespace fs = std::filesystem;
using fixture::Tag;
using fixture::TagType;
using circuit::contracts::AttributeKey;
using circuit::contracts::SavedAttribute;
using enum circuit::contracts::AttributeOperation;
constexpr circuit::entity::Uuid realm{192, 317};

WorldDump one(EntityKind kind) {
    WorldDump state;
    state.entity_namespace = realm;
    state.next_entity_id = 1;
    state.time = 711;
    auto& level = state.level(DimensionId::overworld);
    level.chunks.push_back({.pos = {0, 0}});
    auto& e = level.entities.emplace_back(kind);
    e.assign_spawn_id({state.next_entity_id++});
    e.uuid = {51, 67};
    e.last_tick = state.time;
    e.position = {4.5, 64, 3.5};
    e.seeded = true;
    if (e.undead_family()) e.undead().no_ai = true;
    else if (e.has_ground_body()) e.hostile_mob().no_ai = true;
    else if (kind != EntityKind::endermite) e.animal().no_gravity = e.animal().timers.no_ai = true;
    if (kind == EntityKind::endermite) e.own_random = circuit::gameplay::animal::birth_random(e.id);
    if (kind == EntityKind::chicken) e.animal().timers.egg_lay_time = 1234;
    return state;
}

const Tag* entry(const Tag& creature, std::string_view id) {
    for (const auto& item : creature.find("attributes")->items())
        if (item.find("id")->text() == id) return &item;
    return nullptr;
}

std::vector<SavedAttribute> sorted(const Entity& e) {
    auto list = circuit::gameplay::export_attributes(e);
    std::ranges::sort(list, {}, &SavedAttribute::key);
    return list;
}

CIRCUIT_TEST("bases and modifiers of a creature and its raised health pass through Anvil") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        for (const auto kind : {EntityKind::cow, EntityKind::pig, EntityKind::chicken, EntityKind::endermite, EntityKind::zombie,
                                EntityKind::skeleton, EntityKind::husk, EntityKind::zombie_villager, EntityKind::villager,
                                EntityKind::creeper, EntityKind::spider, EntityKind::warden, EntityKind::magma_cube,
                                EntityKind::enderman, EntityKind::witch, EntityKind::cat, EntityKind::blaze, EntityKind::breeze,
                                EntityKind::horse, EntityKind::wolf, EntityKind::cod, EntityKind::iron_golem}) {
            const auto label = std::format("{} {}", version, circuit::gameplay::entity_kind_name(kind));
            WorldDump state;
            if (kind == EntityKind::cod) {
                state = one(EntityKind::endermite);
                auto& e = state.level(DimensionId::overworld).entities.front();
                e.set_kind(kind);
                e.fish().no_ai = true;
            } else state = one(kind);
            auto& body = state.level(DimensionId::overworld).entities.front();
            const float own = body.own_health();
            std::vector<SavedAttribute> list{
                {AttributeKey::max_health, own + 24., {{"pack:stout", 2., add_value}}},
                {AttributeKey::scale, 1.5, {}},
                {AttributeKey::movement_speed, .125, {{"minecraft:random", .5, add_multiplied_total}, {"pack:run", .25, add_multiplied_base}}},
            };
            require(circuit::gameplay::import_attributes(body, list, bundle.protocol), label);
            const float hp = own + 20.f;
            if (body.undead_family()) body.undead().health = hp;
            else if (body.has_ground_body()) body.hostile_mob().health = hp;
            else if (body.fish_family()) body.fish().health = hp;
            else if (kind == EntityKind::endermite) body.endermite().health = hp;
            else require(body.set_animal_health(hp, 0.f), label);
            fixture::Directory dir;
            const auto path = dir.root / "world";
            const auto written = anvil::export_world(state, bundle, path, {.expected_entity_namespace = realm});
            require(written && written->entities == 1, label + (written ? "" : ": " + written.error()));
            const auto region = fixture::read(path, "entities");
            const auto& saved = region.find("Entities")->items().at(0);
            require(*saved.find("Health") == Tag::float_(hp), label + " health");
            const auto* most = entry(saved, "minecraft:max_health");
            require(most && *most->find("base") == Tag::double_(own + 24.) &&
                    *most->find("modifiers")->items().at(0).find("operation") == Tag::string("add_value"), label + " maximum");
            require(entry(saved, "minecraft:scale") && entry(saved, "minecraft:movement_speed")->find("modifiers")->items().size() == 2,
                    label + " list");
            const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
            require(read && read->report.unsupported.empty() && read->state.overworld().entities.size() == 1,
                    label + (read ? ": " + (read->report.unsupported.empty() ? "" : read->report.unsupported.begin()->first) : ": " + read.error()));
            const auto& back = read->state.overworld().entities.front();
            require(sorted(back) == sorted(body) && back.maximum_health() == own + 26.f, label + " attributes");
            const auto again = dir.root / "again";
            require(anvil::export_world(read->state, bundle, again, {.expected_entity_namespace = realm}).has_value(), label);
            const auto second = fixture::read(again, "entities");
            require(*second.find("Entities")->items().at(0).find("Health") == Tag::float_(hp), label + " health again");
        }
    }
}

CIRCUIT_TEST("an attribute list beyond its limits is refused with its creature") {
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.4", portal_rules);
    auto state = one(EntityKind::cow);
    auto& body = state.level(DimensionId::overworld).entities.front();
    require(circuit::gameplay::import_attributes(body, {{AttributeKey::scale, 1.5, {{"pack:a", 1., add_value}}}}, 769), "one entry");
    fixture::Directory dir;
    const auto path = dir.root / "world";
    require(anvil::export_world(state, bundle, path, {.expected_entity_namespace = realm}).has_value(), "export");
    auto region = fixture::read(path, "entities");
    const auto good = region.find("Entities")->items().at(0);
    const auto refused = [&](const Tag& attributes) {
        auto bad = good;
        bad.set("attributes", attributes);
        auto actors = Tag::list(TagType::compound);
        actors.push(bad);
        region.set("Entities", actors);
        fixture::Directory scratch;
        fs::create_directory(scratch.root / "region");
        fixture::write(scratch.root, region);
        fs::copy_file(scratch.root / "region/r.0.0.mca", path / "entities/r.0.0.mca", fs::copy_options::overwrite_existing);
        const auto read = anvil::import_world(path, bundle, {.entity_namespace = realm});
        return !read || (read->state.overworld().entities.empty() && !read->report.unsupported.empty());
    };
    const auto scale = good.find("attributes")->items().at(0);
    require(!refused(*good.find("attributes")), "the list itself");
    auto list = Tag::list(TagType::compound);
    list.push(scale);
    list.push(scale);
    require(refused(list), "twice the same attribute");
    const auto with = [&](std::string key, Tag value) {
        auto item = scale;
        item.set(std::move(key), std::move(value));
        auto out = Tag::list(TagType::compound);
        out.push(std::move(item));
        return out;
    };
    require(refused(with("id", Tag::string("minecraft:camera_distance"))), "an attribute of the later release");
    require(refused(with("id", Tag::string("pack:own"))), "an unknown attribute");
    require(refused(with("base", Tag::float_(1.f))), "a base of another type");
    require(refused(with("more", Tag::byte(1))), "an unknown field");
}
} // namespace
