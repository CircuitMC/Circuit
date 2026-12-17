// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/gameplay/internal.hpp"
#include "rule_stub.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <format>
#include <limits>
#include <optional>
#include <string_view>

namespace {
using namespace circuit::gameplay;
using circuit::test::require;

Entity of(EntityKind kind) {
    Entity e;
    e.id = circuit::contracts::EntityId{1};
    e.set_kind(kind);
    switch (kind) {
    case EntityKind::item: e.item().stack = {items::stone, 3}; break;
    case EntityKind::falling_block: e.falling().carried = blocks::stone(); break;
    case EntityKind::primed_tnt: e.tnt().fuse = 80; break;
    case EntityKind::experience_orb: e.orb().experience = 7; break;
    case EntityKind::boat: e.boat().variant = 2; e.boat().status = 1; break;
    case EntityKind::minecart: e.minecart().yaw = 90.0f; break;
    case EntityKind::arrow: e.arrow().life = 20; e.arrow().fire = 100; break;
    case EntityKind::chicken: case EntityKind::cow: case EntityKind::sheep:
        e.seeded = true;
        e.animal().timers.no_ai = e.animal().no_gravity = true;
        if (kind == EntityKind::chicken) e.animal().timers.egg_lay_time = 0;
        break;
    default: break;
    }
    return e;
}

void expect(const Entity& e, std::optional<std::string_view> fault, std::string_view label) {
    const auto got = entity_payload_fault(e);
    require(got == fault, std::format("{}: {} instead of {}", label, got.value_or("none"), fault.value_or("none")));
}
} // namespace

CIRCUIT_TEST("the entity header holds what every kind has") {
    Entity e = of(EntityKind::arrow);
    e.position = {1.5, 2.0, 3.5};
    const EntityHeader& header = e;
    require(header.id == e.id && header.kind == EntityKind::arrow && header.position == e.position, "the header is the entity's");
    Entity other = e;
    other.arrow().life = 21;
    require(static_cast<const EntityHeader&>(other) == header && !(other == e), "kind fields are outside the header and still compared");
}

CIRCUIT_TEST("each kind's own fields are checked and the others must keep their defaults") {
    for (const auto kind : {EntityKind::item, EntityKind::falling_block, EntityKind::primed_tnt, EntityKind::arrow, EntityKind::snowball,
                            EntityKind::minecart, EntityKind::boat, EntityKind::experience_orb})
        expect(of(kind), std::nullopt, entity_kind_name(kind));
    auto e = of(EntityKind::item);
    e.item().stack.count = 0;
    expect(e, "entity stack", "an empty item");
    e = of(EntityKind::item);
    e.kind = EntityKind::primed_tnt;
    expect(e, "entity state of another kind", "an item with a fuse");
    e = of(EntityKind::primed_tnt);
    e.tnt().fuse = 40000;
    expect(e, "primed TNT fuse", "a fuse beyond a short");
    e = of(EntityKind::falling_block);
    e.falling().carried = blocks::air();
    expect(e, "falling block state", "a falling block of air");
    e = of(EntityKind::boat);
    e.boat().variant = 99;
    expect(e, "boat state", "an unknown boat");
    e = of(EntityKind::minecart);
    e.minecart().yaw = 400.0f;
    expect(e, "minecart yaw", "a yaw beyond a turn");
    e = of(EntityKind::experience_orb);
    e.orb().orbs = 0;
    expect(e, "experience orb state", "no orbs");
    e = of(EntityKind::snowball);
    e.kind = EntityKind::item;
    expect(e, "entity state of another kind", "a snowball with a stack");
}

CIRCUIT_TEST("entity descriptors cover all eight typed payloads and the flat checkpoint projection") {
    require(!entity_descriptor(EntityKind{}) && !entity_descriptor(static_cast<EntityKind>(entity_kind_count)), "invalid ids");
    for (std::uint8_t i = 1; i < entity_kind_count; ++i) {
        const auto k = static_cast<EntityKind>(i);
        const auto& d = *entity_descriptor(k);
        auto e = of(k);
        require(d.kind == k && d.payload_version == (k == EntityKind::item ? 2 : 1) && d.tick && d.width > 0 && d.height > 0 &&
                !d.wire_type.empty() && d.wire_type == entity_kind_name(k) && e.matches_kind(), "descriptor");
        Entity copy;
        copy.id = e.id;
        copy.seeded = e.seeded;
        copy.own_random = e.own_random;
        require(copy.restore_fields(k, e.fields()) && d.equal_payload(e, copy) && e == copy, "record round trip");
        const auto before = copy;
        auto foreign = e.fields();
        if (k == EntityKind::primed_tnt) foreign.orbs = 3;
        else foreign.fuse = 10;
        require(!copy.restore_fields(k, foreign) && copy == before, "foreign fields are rejected atomically");
    }
    require(entity_type_name(EntityKind::boat, 2) == boat_types[2], "wire variant");
}

CIRCUIT_TEST("item rotation belongs to the drop and preserves inactive legacy signs") {
    auto item = of(EntityKind::item);
    auto fields = item.fields();
    fields.yaw = -0.0f;
    fields.item_rotation = {335.652008056640625f, -0.0f};
    require(item.restore_fields(item.kind, fields) && item.item().rotation.bits() == 0x43a7d37580000000ULL &&
            std::signbit(item.saved_yaw()), "item and inactive minecart angles are separate");
    auto foreign = of(EntityKind::minecart);
    auto other = foreign.fields();
    other.item_rotation.pitch = -0.0f;
    require(!foreign.restore_fields(foreign.kind, other) && foreign.minecart().yaw == 90.0f, "foreign negative zero");
    for (float bad : {std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
        fields.item_rotation.yaw = bad;
        require(!item.restore_fields(item.kind, fields), "invalid projected angles");
        item.item().rotation.pitch = bad;
        expect(item, "item rotation", "nonfinite angle");
    }
    item.set_kind(EntityKind::item);
    require(!item.item().rotation.bits(), "new drop has positive zeros");
}

CIRCUIT_TEST("stationary animal records require a species-specific payload and seeded static state") {
    using Species = circuit::contracts::AnimalSpecies;
    require(!animal_kind(Species{}) && !animal_kind(static_cast<Species>(255)) && !animal_species(EntityKind::item),
            "no fallback species");
    for (auto kind : {EntityKind::chicken, EntityKind::cow, EntityKind::sheep}) {
        auto e = of(kind);
        expect(e, std::nullopt, "valid stationary timers");
        require(animal_kind(*animal_species(kind)) == kind && !e.has_active_kind(), "inactive typed record");
        auto invalid = [&](auto modify) {
            auto other = e;
            modify(other);
            expect(other, "stationary animal state", "reject invalid payload or header");
        };
        invalid([](Entity& v) { v.seeded = false; });
        invalid([](Entity& v) { v.own_random = std::uint64_t{1} << 48; });
        invalid([](Entity& v) { v.velocity.z = 0.01; });
        invalid([](Entity& v) { v.velocity.x = std::numeric_limits<double>::quiet_NaN(); });
        invalid([](Entity& v) { v.piston_push.y = -0.125; });
        invalid([](Entity& v) { v.fall_distance = 0.5; });
        invalid([](Entity& v) { v.animal().no_gravity = false; });
        invalid([](Entity& v) { v.animal().timers.no_ai = false; });
        invalid([](Entity& v) {
            auto& egg = v.animal().timers.egg_lay_time;
            if (egg) egg.reset();
            else egg = 0;
        });
        auto changed = e;
        changed.kind = kind == EntityKind::cow ? EntityKind::sheep : EntityKind::cow;
        require(!changed.matches_kind(), "shared timer schema retains the species slot");
        const auto original = e;
        auto f = e.fields();
        f.stack.damage = 1;
        require(!e.restore_fields(kind, f) && e == original, "no hidden stack for new kinds");
        f = e.fields();
        f.yaw = -0.0f;
        require(!e.restore_fields(kind, f) && e == original, "no inactive signed zero");
        f = e.fields();
        f.animal.reset();
        require(!e.restore_fields(kind, f) && e == original, "missing payload");
        f = e.fields();
        require(!e.restore_fields(EntityKind::snowball, f) && e == original, "animal data cannot hide in an older kind");
    }
}

namespace {
struct AnimalContext final : circuit::test::rules::RuleStub {
    using RuleStub::RuleStub;
    Entity saved;
    const Entity* peek_entity(EntityId id) override { return id == saved.id ? &saved : nullptr; }
    // The inherited mutable lookup throws on any touch.
    std::vector<EntityId> entities_in_cells(BlockPos low, BlockPos high) override {
        const auto cell = circuit::contracts::block_of(saved.position);
        if (cell.x < low.x || cell.y < low.y || cell.z < low.z || cell.x > high.x || cell.y > high.y || cell.z > high.z)
            return {};
        return {saved.id};
    }
};
} // namespace

CIRCUIT_TEST("stationary animal queries use float dimensions and reach two cells below the search") {
    using Species = circuit::contracts::AnimalSpecies;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        AnimalContext ctx(**circuit::contracts::BundleRegistry::select_for_simulation(id));
        for (auto species : {Species::chicken, Species::cow, Species::sheep}) {
            auto& e = ctx.saved;
            e = of(*animal_kind(species));
            e.position = {0, -0.125, 0};
            for (int age : {-1, 0, 1}) {
                e.animal().timers.age = age;
                const auto expected = *animal::dimensions(species, age);
                const auto box = detail::entity_box(e);
                require(box.min_x == -expected.width / 2.0 && box.max_x == expected.width / 2.0 &&
                        box.max_y == e.position.y + expected.height && box.min_y == e.position.y,
                        "exact widened width and height at maturity");
                const auto hits = detail::entities_intersecting(ctx, {-1, 1, -1, 1, 2, 1});
                require(hits.size() == (age >= 0 && species != Species::chicken ? 1u : 0u), "negative feet and upper slice");
                require(detail::entities_intersecting(ctx, {-1, box.max_y, -1, 1, 2, 1}).empty(), "touching faces");
            }
        }
        for (auto kind : {EntityKind::chicken, EntityKind::cow, EntityKind::sheep, EntityKind{}, static_cast<EntityKind>(255)}) {
            ctx.saved = of(EntityKind::chicken);
            if (animal_species(kind)) ctx.saved = of(kind);
            else ctx.saved.kind = kind;
            const auto original = ctx.saved;
            bool refused = false;
            try {
                run_entity(ctx, ctx.saved.id);
            } catch (const std::invalid_argument&) {
                refused = true;
            }
            require(refused && ctx.saved == original, "unavailable tick rejected before mutable access");
        }
    }
}
