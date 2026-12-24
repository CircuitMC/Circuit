// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"
#include <cmath>

namespace {
using namespace circuit::test;
using dispenser::Rack;

ItemStack tagged(std::uint16_t item, int protocol) {
    const auto patch = ComponentPatch::make(protocol, {{0, {std::byte{10}, std::byte{1}, std::byte{0},
        std::byte{1}, std::byte{'x'}, std::byte{1}, std::byte{0}}}}, {}, {});
    return {item, 3, 0, patch};
}

void check_shot(const Entity& shot, const ItemStack& input, int protocol) {
    auto one = input;
    one.count = 1;
    if (input.item == items::arrow || input.item == items::spectral_arrow || input.item == items::tipped_arrow) {
        require(shot.kind == EntityKind::arrow && shot.arrow().shot.has_value(), "dispenser arrow");
        const auto& a = *shot.arrow().shot;
        require(a.ownerless && a.has_origin && a.owner == PlayerKey{} && !a.critical && !a.pickup_disabled &&
                !a.creative_only && !a.launched && !a.left_owner && a.weapon.empty(), "fresh recoverable arrow");
        require(a.projectile == (one == ItemStack{items::arrow, 1} ? ItemStack{} : one) &&
                a.copies_data == (protocol == 772 && !one.components.empty()), "arrow item and data mirror");
        return;
    }
    const auto kind = input.item == items::snowball ? EntityKind::snowball :
                      input.item == items::experience_bottle ? EntityKind::experience_bottle : EntityKind::egg;
    require(shot.kind == kind, "correct thrown item");
    const auto& thrown = kind == EntityKind::snowball ? shot.snowball().thrown :
                         kind == EntityKind::egg ? shot.egg().thrown : shot.experience_bottle().thrown;
    const bool plain = one.components.empty() && one.item != items::brown_egg && one.item != items::blue_egg;
    require(thrown && thrown->ownerless && !thrown->launched && !thrown->left_owner &&
            thrown->owner == PlayerKey{} && thrown->projectile == (plain ? ItemStack{} : one),
            "one ownerless projectile with its original components");
}

CIRCUIT_TEST("dispenser projectile racks launch off six faces and restore before and after firing") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto facing : {Direction::down, Direction::up, Direction::north,
                            Direction::south, Direction::west, Direction::east}) {
            const auto dir = offset(facing);
            const auto level = dir.dy ? DimensionId::overworld : dir.dx ? DimensionId::the_nether : DimensionId::the_end;
            Rack rack(game, level);
            const auto protocol = rack.bundle.protocol;
            auto data = std::make_shared<GameData>();
            data->arrow_effects_of = [](const ItemStack&) { return GameData::ArrowEffects{}; };
            rack.options.data = std::move(data);
            rack.open(rack.strict->dump());
            std::vector<ItemStack> rows{{items::arrow, 3}, tagged(items::spectral_arrow, protocol),
                tagged(items::tipped_arrow, protocol), tagged(items::snowball, protocol),
                {items::egg, 3}, tagged(items::experience_bottle, protocol)};
            if (protocol == 772) {
                rows.push_back({items::blue_egg, 3});
                rows.push_back({items::brown_egg, 3});
            }
            std::vector<CommandBody> setup, power;
            const auto machine = [](std::size_t i) { return BlockPos{6, 12 + 7 * static_cast<int>(i), 6}; };
            for (std::size_t i = 0; i < rows.size(); ++i) {
                const auto p = machine(i);
                append(setup, {place(p, blocks::dispenser(facing)), InsertItem{p, 0, rows[i]}});
                power.push_back(place(p.relative(dir.dy ? Direction::west : Direction::down), blocks::redstone_block()));
            }
            rack.step(std::move(setup));
            rack.step(std::move(power));
            rack.step();
            const auto armed = rack.step();
            require(armed.level(level).entities.empty(), "no early launches");
            rack.open(armed);
            const auto result = rack.step();
            const auto& fired = result.level(level);
            require(fired.entities.size() == rows.size() && fired.block_entities.size() == rows.size(),
                    "every powered outlet produces exactly one projectile");
            const auto events = rack.strict->trace();
            for (std::size_t i = 0; i < rows.size(); ++i) {
                const auto p = machine(i);
                const auto effect = std::ranges::find_if(events, [&](const auto& e) {
                    return e.kind == TraceKind::level_event && e.pos == p;
                });
                require(effect != events.end() && effect - events.begin() >= 3 && events.end() - effect >= 2 &&
                        effect[-3].kind == TraceKind::entity_spawned && effect[-2].kind == TraceKind::entity_spawn_position &&
                        effect[-1].kind == TraceKind::entity_spawn_velocity && effect->key.phase == Phase::block_ticks &&
                        effect->dimension == level && effect->a == 1002 && !effect->b &&
                        effect[1].kind == TraceKind::level_event && effect[1].a == 2000 && effect[1].pos == p &&
                        effect[1].b == std::to_underlying(facing), "sound and matching smoke follow the launch");
                const auto id = EntityId{effect[-3].a};
                const auto body = rack.strict->appearance(level, id);
                require(body && body == rack.oracle->appearance(level, id) && body->seeded, "seeded launch snapshot");
                check_shot(*body, rows[i], protocol);
                require(body->position == Vec3{6.5 + .7 * dir.dx, p.y + .5 + (.7 * dir.dy + .1), 6.5 + .7 * dir.dz},
                        "exact outlet even when facing down");
                const bool bottle = rows[i].item == items::experience_bottle;
                const auto speed = bottle ? 1.375f : 1.1f;
                const auto spread = bottle ? .0516825 : .103365;
                require(std::abs(body->velocity.x / speed - dir.dx) < spread &&
                        std::abs(body->velocity.y / speed - dir.dy) < spread &&
                        std::abs(body->velocity.z / speed - dir.dz) < spread, "bounded per-axis spread");
                const auto station = std::ranges::find_if(fired.block_entities, [&](const auto& be) { return be.first == p; });
                auto left = rows[i];
                left.count = 2;
                require(station != fired.block_entities.end() && station->second.slots.at(0) == left,
                        "one item consumed without changing the remainder");
            }
            const auto continued = rack.step();
            rack.open(result);
            require(rack.step() == continued, "cold release keeps velocity, launch flags and private random streams");
        }
    }
}

CIRCUIT_TEST("dispenser projectile refusal retains ammunition and emits no launch effects") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (int refusal = 0; refusal < 4; ++refusal) {
            Rack rack(game, DimensionId::overworld, refusal == 0 ? player_rules : portal_rules);
            const BlockPos pos{5, refusal == 1 ? 319 : 45, 5};
            const auto face = refusal == 1 ? Direction::up : Direction::east;
            const auto item = refusal == 3 ? items::tipped_arrow : items::arrow;
            rack.step({place(pos, blocks::dispenser(face)), insert(pos, 0, item, 3)});
            rack.step({place(pos.relative(Direction::down), blocks::redstone_block())});
            rack.step();
            auto state = rack.step();
            if (refusal == 2) state.next_entity_id = UINT64_MAX;
            rack.open(state);
            const auto result = rack.step();
            const auto& level = result.level(rack.level);
            if (refusal == 1) {
                // Both official servers launch above the highest block.
                require(level.entities.size() == 1 && level.entities[0].position.y >= 320 &&
                        level.block_entities.at(0).second.slots.at(0) == ItemStack{item, 2}, "above the build limit");
                continue;
            }
            require(level.entities.empty() && level.block_entities.at(0).second.slots.at(0) == ItemStack{item, 3} &&
                    std::ranges::none_of(rack.strict->trace(), [](const auto& e) { return e.kind == TraceKind::level_event; }),
                    "old rules, exhausted ids or missing arrow decoder");
        }
    }
}

CIRCUIT_TEST("dispenser projectile crosses into a loaded neighbor and waits when only the border is loaded") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto edge : {15, 47}) {
        Rack rack(game, DimensionId::overworld);
        const BlockPos p{edge, 45, 5};
        const auto front = p.relative(Direction::east);
        rack.step({place(p, blocks::dispenser(Direction::east)), insert(p, 0, items::arrow, 3)});
        rack.step({place(p.relative(Direction::down), blocks::redstone_block())});
        rack.step();
        const auto armed = rack.step();
        rack.open(armed);
        const auto world = rack.step();
        const auto& level = world.level(rack.level);
        const auto stack = level.block_entities.at(0).second.slots.at(0);
        const auto events = of_kind(rack.strict->trace(), TraceKind::level_event);
        if (edge == 15) {
            const auto launch = rack.strict->appearance(rack.level, {1});
            require(launch && block_of(launch->position) == front && stack == ItemStack{items::arrow, 2} &&
                    events.size() == 2 && events[0].a == 1002 && events[1].a == 2000,
                    "the neighbor of a level 31 column is already loaded");
        } else {
            // A ticking column (level <= 32) always loads the next one.
            // The first unloaded outlet lies beyond the level 33 border.
            require(!rack.strict->block(rack.level, front) && level.entities.empty() &&
                    stack == ItemStack{items::arrow, 3} && events.empty(), "a border cannot run scheduled ticks");
        }
    }
}

CIRCUIT_TEST("dispenser projectile clicks are distinct from silent dropper transfers to empty or full barrels") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (const auto rules : {player_rules, portal_rules}) {
        Rack rack(game, DimensionId::overworld, rules);
        constexpr BlockPos empty{2, 8, 3}, dropper{5, 8, 3}, open{8, 8, 3}, full{11, 8, 3};
        const auto input = open.relative(Direction::south), blocked = full.relative(Direction::south);
        std::vector<CommandBody> setup, power;
        for (auto p : {empty, dropper, open, full}) {
            setup.push_back(place(p, blocks::dispenser(Direction::south, p != empty)));
            power.push_back(place(p.relative(Direction::north), blocks::redstone_block()));
        }
        for (auto p : {open, full}) {
            setup.push_back(place(p.relative(Direction::south), blocks::barrel(Direction::south)));
            setup.push_back(insert(p, 0, items::arrow, 3));
        }
        for (int i = 0; i < 27; ++i) setup.push_back(insert(blocked, static_cast<std::uint8_t>(i), items::stone, 64));
        rack.step(std::move(setup));
        rack.step(std::move(power));
        rack.step();
        rack.step();
        const auto result = rack.step();
        const auto& state = result.level(rack.level);
        const auto contents = [&](BlockPos p) {
            const auto it = std::ranges::find_if(state.block_entities, [&](const auto& e) { return e.first == p; });
            require(it != state.block_entities.end(), "barrel or dropper remains");
            return it->second.slots.at(0);
        };
        require(state.entities.empty() && contents(open) == ItemStack{items::arrow, 2} &&
                contents(input) == ItemStack{items::arrow, 1} && contents(full) == ItemStack{items::arrow, 3} &&
                contents(blocked) == ItemStack{items::stone, 64}, "a failed transfer leaves both stacks unchanged");
        std::vector<BlockPos> clicks;
        for (const auto& e : rack.strict->events()) {
            if (e.kind != TraceKind::level_event) continue;
            require(e.a == 1001 && !e.b && !e.c && e.key.phase == Phase::block_ticks, "only a local empty click");
            clicks.push_back(e.pos);
        }
        if (rules == portal_rules)
            require(clicks.size() == 2 && std::ranges::count(clicks, empty) == 1 &&
                    std::ranges::count(clicks, dropper) == 1, "both empty devices click and neither emits smoke");
        else require(clicks.empty(), "old replays have no empty sound events");
    }
}

CIRCUIT_TEST("dispenser projectile splash bottles retain an unowned stack across launch and impact") {
    constexpr BlockPos machine{4, 15, 3};
    constexpr PlayerKey target{17, 29};
    constexpr Vec3 feet{4.5, 15, 6.5};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto rules : {player_rules, portal_rules}) {
        Rack rack(game, DimensionId::overworld, rules);
        auto bottle = tagged(items::splash_potion, rack.bundle.protocol);
        bottle.count = 1;
        rack.step({place(machine, blocks::dispenser(Direction::south)), InsertItem{machine, 0, bottle},
                   place({4, 14, 6}, blocks::stone()), PlayerPresence{target, feet}, PlayerMode{target, 0}});
        rack.step({place(machine.relative(Direction::north), blocks::redstone_block())});
        rack.step();
        const auto armed = rack.step();
        const auto rejected = rack.step();
        require(rejected.level(rack.level).entities.empty() &&
                rejected.level(rack.level).block_entities.at(0).second.slots.at(0) == bottle,
                "no decoder means no launch or item cost");
        auto data = std::make_shared<GameData>();
        data->splash_effects_of = [bottle](const ItemStack& carried) {
            require(carried == bottle, "the carried potion keeps every component until impact");
            GameData::SplashEffects result;
            result.instant = true;
            result.color = 1122867;
            result.effects.emplace_back(6, effects::Level{0, 1});
            return result;
        };
        rack.options.data = std::move(data);
        rack.open(armed);
        const auto fired = rack.step();
        if (rules != portal_rules) {
            require(fired == rejected, "the old rules still retain splash potions with a decoder");
            continue;
        }
        const auto& state = fired.level(rack.level);
        require(state.entities.size() == 1 && state.block_entities.at(0).second.slots.at(0).empty(),
                "exactly one ordinary launch consumes the bottle");
        const auto& body = state.entities.front();
        require(body.kind == EntityKind::splash && body.splash().thrown.has_value(), "a potion exists in flight");
        const auto& shot = *body.splash().thrown;
        require(shot.ownerless && shot.owner == PlayerKey{} && shot.projectile == bottle && shot.launched &&
                shot.left_owner, "no inferred owner or player immunity");
        const auto admission = rack.admit;
        const auto result = rack.step({PlayerPresence{target, feet}});
        require(result.players.at(0).avatar->living.health == 14 && result.level(rack.level).entities.empty(),
                "direct contact applies six damage and retires the source");
        const auto events = rack.strict->trace();
        const auto hit = std::ranges::find(events, TraceKind::player_splash_source, &TraceRecord::kind);
        const auto effect = std::ranges::find(events, TraceKind::splash_hit, &TraceRecord::kind);
        require(hit < effect && effect != events.end() && !hit->a && !hit->b && hit->c == body.id.value &&
                hit[1].kind == TraceKind::player_hurt && effect->a == body.id.value &&
                effect->b == 2007 && effect->c == 1122867, "only the direct entity is linked to indirect magic");
        rack.open(fired);
        rack.admit = admission;
        require(rack.step({PlayerPresence{target, feet}}) == result && rack.strict->trace() == events,
                "cold launch reproduces damage, color and origin");
    }
}

} // namespace
