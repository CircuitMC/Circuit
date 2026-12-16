// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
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
