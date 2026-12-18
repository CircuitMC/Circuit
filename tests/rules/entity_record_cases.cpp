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

CIRCUIT_TEST("breeding damage and death preserve each species limit and the observer-independent state") {
    for (auto kind : {EntityKind::cow, EntityKind::sheep, EntityKind::chicken}) {
        auto e = of(kind);
        const auto hp = static_cast<std::uint8_t>(kind == EntityKind::cow ? 10 : kind == EntityKind::sheep ? 8 : 4);
        e.animal().injury = {hp, 9, 1};
        require(entity_payload_fault(e).has_value(), "stationary records do not carry void damage");
        e.animal().timers.no_ai = e.animal().no_gravity = false;
        e.animal().activity.origin = animal::BreedOrigin::born;
        require(!entity_payload_fault(e), "the lethal hit begins the first of twenty turns");
        auto copy = e;
        copy.animal().injury = {};
        require(copy.restore_fields(kind, e.fields()) && e == copy, "record projection");
        WorldDump state;
        auto& life = state.level(circuit::contracts::DimensionId::overworld).entities.emplace_back(e).animal().injury;
        const auto first = digest(state);
        life = {hp, 0, 18};
        const auto later = digest(state);
        life.death_time = 19;
        require(later != first && digest(state) != later, "last visible turn is distinct");
        for (AnimalInjury bad : {AnimalInjury{0, 1, 0}, {1, 1, 0}, {hp, 0, 0}, {hp, 10, 1}, {hp, 9, 2},
                                 {hp, 0, 20}, {99, 9, 1}}) {
            copy.animal().injury = bad;
            require(entity_payload_fault(copy).has_value() && !e.restore_fields(kind, copy.fields()),
                    "invalid injury rejected before mutation");
        }
        require(e.animal().injury == AnimalInjury{hp, 9, 1}, "retain all fields after rejection");
    }
}

CIRCUIT_TEST("an End return is distinct from entry, cooldown and every legacy item state") {
    using circuit::contracts::DimensionId;
    constexpr auto end = DimensionId::the_end;
    constexpr auto surface = DimensionId::overworld;
    // Preserve the eight-byte legacy fields plus the optional contact.
    // Items must still fit the existing entity variant without growing it.
    static_assert(sizeof(ItemPortalState) == 8 + sizeof(std::optional<circuit::contracts::BlockPos>));
    static_assert(sizeof(ItemPayload) <= sizeof(AnimalPayload));
    auto item = of(EntityKind::item);
    item.item().portal = {false, 0, true};
    const auto& back = item.item().portal;
    require(back.valid() && back.waiting() && back.active() && back.accepts(end) && !back.accepts(surface) &&
            !back.accepts(DimensionId::the_nether) && !entity_payload_fault(item), "return contact belongs in the End");
    Entity copy;
    require(copy.restore_fields(EntityKind::item, item.fields()) && copy.item() == item.item(), "return survives projection");
    WorldDump state;
    state.level(end).entities.push_back(item);
    const auto key = digest(state);
    for (const auto& other : {ItemPortalState{}, ItemPortalState{true, 0}, ItemPortalState{false, INT32_MAX}}) {
        state.level(end).entities.front().item().portal = other;
        require(key != digest(state), "a different next turn has a different digest");
    }
    for (const auto& invalid : {ItemPortalState{true, 0, true}, {false, 1, true}, {false, -1, true}}) {
        auto bad = item.fields();
        bad.item_portal = invalid;
        require(!invalid.valid() && !copy.restore_fields(EntityKind::item, bad) && copy.item() == item.item(),
                "bad return fields leave the original intact");
    }
}

CIRCUIT_TEST("dropped item gravity is independent of its origin and portal state") {
    auto item = of(EntityKind::item);
    require(!item.gravity_free_item(), "ordinary stack");
    WorldDump initial;
    initial.level(circuit::contracts::DimensionId::overworld).entities.push_back(item);
    auto changed = initial;
    changed.level(circuit::contracts::DimensionId::overworld).entities.front().item().no_gravity = true;
    require(digest(initial) != digest(changed), "gravity changes future motion and the digest");
    for (bool summoned : {false, true}) {
        item.item().command_summon = summoned;
        item.item().no_gravity = true;
        for (auto visit : {ItemPortalState{}, ItemPortalState{true, 0}, ItemPortalState{false, 299}}) {
            item.item().portal = visit;
            const auto fields = item.fields();
            Entity restored;
            require(fields.item_no_gravity && restored.restore_fields(EntityKind::item, fields) &&
                    restored.gravity_free_item() && restored.item() == item.item(), "independent flags survive");
            auto foreign = of(EntityKind::arrow).fields();
            foreign.item_no_gravity = true;
            require(!restored.restore_fields(EntityKind::arrow, foreign) && restored.item() == item.item(),
                    "a foreign flag cannot erase the payload");
        }
    }
}

CIRCUIT_TEST("command-summoned items remain item-specific across field projections") {
    const ItemPayload direct{{items::stone, 1}, 3, 4, -1, 12, {3.5f, -2.0f}};
    require(!direct.command_summon && direct.rotation == ItemRotation{3.5f, -2.0f} && direct.pickup_delay == 12,
            "legacy argument order retains angles and ordinary origin");
    auto entity = of(EntityKind::item);
    entity.item().health = 0;
    entity.item().command_summon = true;
    auto fields = entity.fields();
    Entity restored;
    require(fields.command_summon && restored.restore_fields(EntityKind::item, fields) &&
            restored.item() == entity.item() && !entity_payload_fault(restored), "command flag survives field projection");
    fields = of(EntityKind::arrow).fields();
    fields.command_summon = true;
    require(!restored.restore_fields(EntityKind::arrow, fields) && restored.item() == entity.item(), "no foreign flag");
    restored.tick_count = 7;
    restored.item().fire = -1;
    require(!entity_payload_fault(restored), "active command items retain provenance");
    restored.velocity.z = std::numeric_limits<double>::quiet_NaN();
    require(entity_payload_fault(restored).has_value(), "invalid velocity");
}

CIRCUIT_TEST("portal state belongs to item records and invalid projections are atomic") {
    auto item = of(EntityKind::item);
    item.item() = {{items::stone, 1}, 6, 5, -1, 19, {2.5f, -0.0f}, true};
    require(!item.has_item_portal_state(), "the seven-argument constructor retains the old default");
    Entity restored;
    for (const auto state : {ItemPortalState{true, 0}, {false, 1}, {false, 299}, {false, 300}, {false, INT32_MAX}}) {
        item.item().portal = state;
        require(item.has_item_portal_state() && !entity_payload_fault(item), "valid portal item");
        require(restored.restore_fields(EntityKind::item, item.fields()) && restored.item() == item.item() &&
                restored.item().rotation.bits() == item.item().rotation.bits(), "other item fields survive projection");
    }
    const auto before = restored;
    for (const auto state : {ItemPortalState{true, 1}, {false, -1}, {true, INT32_MIN}}) {
        item.item().portal = state;
        require(entity_payload_fault(item) && !restored.restore_fields(EntityKind::item, item.fields()) &&
                restored == before, "invalid pair cannot replace the old payload");
    }
    auto foreign = of(EntityKind::arrow).fields();
    foreign.item_portal.pending = true;
    require(!restored.restore_fields(EntityKind::arrow, foreign) && restored == before, "no foreign action");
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
        const auto version = k == EntityKind::item ? 7 : k == EntityKind::cow ? 5 : animal_species(k) ? 7 : 1;
        require(d.kind == k && d.payload_version == version && d.tick && d.width > 0 && d.height > 0 &&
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
                require(detail::entities_in_section_order(ctx, {e.id}).empty(), "exclude the animal from force responses");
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

namespace {
struct TimerContext final : circuit::test::rules::RuleStub {
    using RuleStub::RuleStub;
    Entity animal;
    std::vector<Entity> drops;
    std::vector<TraceKind> events;
    Tick time{1};
    bool roof{}, full{};
    int touches{};

    Tick now() const override { return time; }
    const Entity* peek_entity(EntityId id) override { return id == animal.id ? &animal : nullptr; }
    Entity* entity(EntityId id) override {
        ++touches;
        return id == animal.id ? &animal : nullptr;
    }
    void relocate_entity(EntityId id, Vec3 position) override {
        require(id == animal.id, "only the animal changes height");
        animal.position = position;
    }
    BlockState load_block(BlockPos pos) override {
        return pos.y == 64 || (roof && pos.y == 67) ? blocks::stone() : blocks::air();
    }
    EntityId spawn_entity(const Entity& e) override {
        if (full) throw std::overflow_error("exhausted entity IDs");
        drops.push_back(e);
        return {1 + drops.size()};
    }
    std::uint32_t record(TraceKind kind, BlockPos, std::uint64_t, std::uint64_t, std::uint64_t) override {
        events.push_back(kind);
        return static_cast<std::uint32_t>(events.size());
    }
};
} // namespace

CIRCUIT_TEST("stationary animal maturity recenters the enlarged box within the available vertical gap") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **circuit::contracts::BundleRegistry::select_for_replay(id, circuit::contracts::player_rules);
        for (auto [kind, h] : {std::pair{EntityKind::chicken, 0.7F}, std::pair{EntityKind::cow, 1.4F}, std::pair{EntityKind::sheep, 1.3F}}) {
            const double d = h / 4.0;
            const auto check = [&](double y, bool roof, double expected) {
                TimerContext ctx(bundle);
                auto& e = ctx.animal;
                e = of(kind);
                e.position = {-0.5, y, 0.5};
                e.animal().timers.age = -1;
                if (kind == EntityKind::chicken) e.animal().timers.egg_lay_time = 2000;
                ctx.roof = roof;
                run_entity(ctx, e.id);
                require(e.position == Vec3{-0.5, expected, 0.5} && e.velocity == Vec3{} && e.animal().timers.age == 0,
                        "adult feet preserve center within the floor and ceiling");
                ++ctx.time;
                run_entity(ctx, e.id);
                require(e.position.y == expected && e.tick_count == 2, "maturity only moves once");
            };
            for (double gap : {0., 1e-8, 1e-6, .001, .06, .125, d-1e-6, d-1e-8, d, d+1e-8, d+1e-6, d+.05, .4999, 1., 3., 7.})
                check(65 + gap, false, std::max(65., 65 + gap - d));
            for (double gap : {-.14, -.10, -.06, -.01, -1e-3, -1e-5, -1e-7, -1e-8, 0., 1e-8, 1e-7, 1e-5, 1e-3, .01, .06, .14}) {
                const double y = 67.0 - h + d + gap;
                check(y, true, std::min(67.0 - h, y - d));
            }
            check(-64, false, -64);
        }
    }
}

CIRCUIT_TEST("stationary animal renewal commits a single drop before updating its parent") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        TimerContext ctx(**circuit::contracts::BundleRegistry::select_for_replay(id, circuit::contracts::player_rules));
        auto& e = ctx.animal;
        e = of(EntityKind::chicken);
        e.position = {15.999999, 72, 3.5};
        e.animal().timers = {-1, 7, 1, true};
        e.own_random = 2026;
        const auto initial = e;
        const auto expected = animal::advance({*animal_species(e.kind), e.animal().timers, e.own_random}).value();
        ctx.full = true;
        bool failed = false;
        try { run_entity(ctx, e.id); } catch (const std::overflow_error&) { failed = true; }
        require(failed && e == initial && ctx.events.empty() && ctx.drops.empty(), "no timer or stream consumption on refusal");
        ctx.full = false;
        run_entity(ctx, e.id);
        const auto saved = e;
        run_entity(ctx, e.id);
        require(e == saved && e.last_tick == ctx.time && e.tick_count == 1 && e.animal().timers == expected.after.timers &&
                e.own_random == expected.after.random_state, "one successful active tick");
        require(ctx.drops.size() == 1 && ctx.events == std::vector{TraceKind::entity_spawned, TraceKind::entity_spawn_position,
                TraceKind::entity_spawn_velocity}, "one ordinary drop sequence");
        const auto& egg = ctx.drops.front();
        require(egg.position == e.position && egg.position.y == 72 - 0.7F / 4.0 && egg.item().stack == ItemStack{items::egg, 1} &&
                egg.item().pickup_delay == 10 && egg.item().age == 0 && egg.item().health == 5 && egg.tick_count == 0, "fresh egg");
        require(egg.item().fire == (ctx.bundle().game_version == "1.21.4" ? -1 : 0), "initial fire field");
        require(egg.velocity.y == 0.2 && std::abs(egg.velocity.x) <= 0.1 && std::abs(egg.velocity.z) <= 0.1 &&
                egg.item().rotation.yaw >= 0 && egg.item().rotation.yaw < 360 && !egg.item().rotation.pitch, "launch and yaw range");
        require(egg.seeded && egg.own_random != e.own_random && !entity_payload_fault(egg), "independent item stream");

        ++ctx.time;
        e.returns = ctx.time + 2;
        const auto waiting = e;
        run_entity(ctx, e.id);
        require(e == waiting, "pending return stays frozen");
        e.returns = 0;
        e.seeded = false;
        const int touches = ctx.touches;
        failed = false;
        try { run_entity(ctx, e.id); } catch (const std::invalid_argument&) { failed = true; }
        require(failed && ctx.touches == touches, "invalid header refused before mutable lookup");
    }
}
