// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"
#include <circuit/gameplay/animal_contact.hpp>

namespace {
using namespace circuit::test;
using dispenser::Rack;

CIRCUIT_TEST("hostile spawn eggs restore an armed rack and match passive births on all six faces") {
    constexpr std::uint16_t eggs[]{
        items::chicken_spawn_egg, items::cow_spawn_egg, items::pig_spawn_egg, items::sheep_spawn_egg,
        items::endermite_spawn_egg, items::creeper_spawn_egg, items::zombie_spawn_egg, items::drowned_spawn_egg,
        items::spider_spawn_egg, items::cave_spider_spawn_egg,
        items::zombified_piglin_spawn_egg, items::skeleton_spawn_egg, items::stray_spawn_egg, items::bogged_spawn_egg,
        items::cod_spawn_egg, items::salmon_spawn_egg, items::tropical_fish_spawn_egg, items::pufferfish_spawn_egg
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto facing : {Direction::down, Direction::up, Direction::north,
                            Direction::south, Direction::west, Direction::east}) {
            const auto dir = offset(facing);
            const auto level = dir.dy ? DimensionId::overworld : dir.dx ? DimensionId::the_nether : DimensionId::the_end;
            Rack rack(game, level);
            auto start = rack.strict->dump();
            start.difficulty = 2;
            rack.open(start);
            std::vector<CommandBody> setup, power;
            const auto machine = [](int i) { return BlockPos{6, 12 + 7 * i, 6}; };
            for (int i = 0; i < std::ssize(eggs); ++i) {
                const auto p = machine(i);
                append(setup, {place(p, blocks::dispenser(facing)), InsertItem{p, 0, {eggs[i], 2}}});
                power.push_back(place(p.relative(dir.dy ? Direction::west : Direction::down), blocks::redstone_block()));
            }
            rack.step(std::move(setup));
            rack.step(std::move(power));
            rack.step();
            const auto armed = rack.step();
            require(armed.level(level).entities.empty(), "no early bodies");
            rack.open(armed);
            const auto result = rack.step();
            const auto& fired = result.level(level);
            const auto events = rack.strict->trace();
            require(fired.block_entities.size() == std::size(eggs) && result.next_entity_id == 1 + std::size(eggs),
                    "one reserved actor per egg");
            for (int i = 0; i < std::ssize(eggs); ++i) {
                const auto p = machine(i);
                const auto front = p.relative(facing);
                const auto call = std::ranges::find_if(events, [&](const auto& e) {
                    return e.kind == TraceKind::spawn_egg_sound && e.pos == front;
                });
                require(call != events.end() && call - events.begin() >= 3 && events.end() - call >= 4 &&
                        call->key.phase == Phase::block_ticks && call->dimension == level &&
                        !call->b && !call->c && spawn_egg_call({&call[-3], 4}),
                        "a complete actor snapshot precedes a dispenser call with no player");
                const auto id = EntityId{call->a};
                const auto body = rack.strict->appearance(level, id);
                require(body && body == rack.oracle->appearance(level, id) && body->seeded &&
                        body->kind == spawn_egg_kind(eggs[i]) &&
                        body->position == Vec3{front.x + .5, static_cast<double>(front.y), front.z + .5} &&
                        body->velocity == Vec3{}, "birth at the front cell base with a private stream");
                const ItemStack left{eggs[i], 1};
                const auto station = std::ranges::find_if(fired.block_entities, [&](const auto& be) { return be.first == p; });
                require(station != fired.block_entities.end() && station->second.slots.at(0) == left &&
                        call[1].kind == TraceKind::inventory_changed && call[1].pos == p && call[1].c == pack_stack(left) &&
                        call[2].kind == TraceKind::level_event && call[2].pos == p && call[2].a == 1000 &&
                        call[3].kind == TraceKind::level_event && call[3].pos == p && call[3].a == 2000 &&
                        call[3].b == std::to_underlying(facing), "exactly one debit followed by click and facing smoke");
            }
            rack.open(armed);
            require(rack.step() == result, "restoring the queued pulse preserves choices and private streams");
        }
    }
}
} // namespace
