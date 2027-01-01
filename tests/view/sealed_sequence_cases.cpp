// SPDX-License-Identifier: AGPL-3.0-only
// Containers with a loot table and no seed, as recorded by structloot/seeds.
#include "command_machine.hpp"
#include <circuit/gameplay/items.hpp>

namespace {
using namespace circuit::test;
using namespace circuit::test::machine;

struct Slot {
    int slot;
    std::string_view item;
    int count;
};
struct Recorded {
    int salt;
    std::vector<Slot> first, second; // in the order of opening
    Slot pot_first, pot_second;
};
// Equal in both releases, for chests and barrels, with the seed 0 or none.
const Recorded recorded[]{
    {11, {{6, "copper_ingot", 1}, {7, "copper_ingot", 8}, {20, "copper_ingot", 3}}, {{2, "iron_ingot", 1}, {5, "iron_ingot", 3}},
     {0, "copper_ingot", 12}, {0, "copper_ingot", 9}},
    {12, {{3, "gold_ingot", 1}, {9, "gold_ingot", 1}, {17, "gold_ingot", 20}, {22, "gold_ingot", 2}, {25, "gold_ingot", 1}},
     {{2, "copper_ingot", 8}, {3, "copper_ingot", 14}, {6, "copper_ingot", 4}, {8, "copper_ingot", 1}, {15, "copper_ingot", 1},
      {23, "copper_ingot", 1}, {24, "copper_ingot", 3}},
     {0, "gold_ingot", 25}, {0, "copper_ingot", 32}}};

std::vector<ItemStack> slots(std::size_t size, const std::vector<Slot>& filled) {
    std::vector<ItemStack> all(size);
    for (const auto& s : filled)
        all[s.slot] = {circuit::gameplay::items::by_name("minecraft:" + std::string(s.item)).value(), static_cast<std::uint8_t>(s.count)};
    return all;
}

CIRCUIT_TEST("seedless containers draw from the sequence of their table in the order of opening") {
    Pack pack;
    std::string entries;
    for (const auto item : {"iron_ingot", "copper_ingot", "gold_ingot", "diamond"})
        entries += std::format(R"({}{{"type":"minecraft:item","name":"minecraft:{}","functions":[{{"function":"minecraft:set_count",)"
                               R"("count":{{"type":"minecraft:uniform","min":1,"max":32}}}}]}})", entries.empty() ? "" : ",", item);
    pack.write("data/p/loot_table/pair.json", std::format(R"({{"type":"minecraft:chest","random_sequence":"p:pair","pools":)"
                                                          R"([{{"rolls":1,"entries":[{}]}}]}})", entries));
    constexpr BlockPos places[]{{4, 64, 4}, {6, 64, 4}};
    const auto at = [](BlockPos p) { return std::format("{} {} {}", p.x, p.y, p.z); };
    for (const auto version : versions) {
        Machine m(version, pack);
        for (const auto& row : recorded) for (const std::string_view block : {"chest", "barrel", "decorated_pot"})
            for (const auto* seed : {"", ",LootTableSeed:0L"}) for (const bool reverse : {false, true}) {
                const auto label = std::format("{} {} salt {}{}{}", version, block, row.salt, seed, reverse ? " reversed" : "");
                m.step({m.run(std::format("random reset p:pair {} false false", row.salt))});
                for (const auto p : places) {
                    m.step({m.run("setblock " + at(p) + " air")});
                    m.step({m.run(std::format("setblock {} {}{{LootTable:\"p:pair\"{}}}", at(p), block, seed))});
                }
                const auto& first = places[reverse];
                const auto& other = places[!reverse];
                const auto state = m.step();
                for (const auto p : places) {
                    const auto* box = block_entity_at(state, p);
                    require(box && box->loot && !box->loot.seed && box->loot.key == "p:pair", label + " is sealed without a seed");
                }
                const bool pot = block == "decorated_pot";
                const auto size = pot ? 1u : 27u;
                auto after = m.step({m.run("execute if items block " + at(first) + " container.* *")});
                require(block_entity_at(after, first)->slots == slots(size, pot ? std::vector{row.pot_first} : row.first),
                        label + ": the first opening");
                require(bool(block_entity_at(after, other)->loot), label + ": the other one stays sealed");
                m.kept(label, 1);
                m.restore(m.strict->dump());
                // Both reads of one command see the single opening.
                after = m.step({m.run("execute if items block " + at(other) + " container.* * if items block " + at(other) + " container.* *")});
                require(block_entity_at(after, other)->slots == slots(size, pot ? std::vector{row.pot_second} : row.second),
                        label + ": the second opening");
            }
    }
}

// structloot/asked: a question about the items opens a sealed container even
// when nothing matches, and a question about its saved data leaves it sealed.
CIRCUIT_TEST("a question about the items of a sealed container opens it") {
    Pack pack;
    pack.write("data/p/loot_table/one.json",
               R"({"type":"minecraft:chest","pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:stick"}]}]})");
    for (const auto version : versions) {
        Machine m(version, pack);
        for (const std::string_view block : {"chest", "barrel", "dispenser"})
            for (const auto& [question, opens] : {std::pair{"if items block 4 64 4 container.* *", true},
                     {"unless items block 4 64 4 container.* *", true}, {"if items block 4 64 4 container.0 barrier", true},
                     {"if data block 4 64 4 Items", false}}) {
                const auto label = std::format("{} {}: {}", version, block, question);
                m.step({m.run("setblock 4 64 4 air")});
                m.step({m.run(std::format("setblock 4 64 4 {}{{LootTable:\"p:one\",LootTableSeed:5L}}", block))});
                const auto after = m.step({m.run(std::format("execute {}", question))});
                const auto* box = block_entity_at(after, {4, 64, 4});
                require(box && bool(box->loot) != opens, label);
                const auto sticks = std::ranges::count_if(box->slots, [](const auto& s) { return s.item == circuit::gameplay::items::stick; });
                require(sticks == (opens ? 1 : 0), label + " with its contents");
            }
    }
}

// structloot/levels: the overworld, the Nether and the End draw in turn from
// one sequence, and a reset in one of them counts for all.
CIRCUIT_TEST("all dimensions draw from one sequence of a loot table") {
    Pack pack;
    pack.write("data/p/loot_table/pair.json",
               R"({"type":"minecraft:chest","random_sequence":"p:pair","pools":[{"rolls":1,"entries":[{"type":"minecraft:item",)"
               R"("name":"minecraft:stick","functions":[{"function":"minecraft:set_count","count":{"type":"minecraft:uniform","min":1,"max":60}}]}]}]})");
    constexpr BlockPos place{4, 70, 4};
    constexpr DimensionId turns[]{DimensionId::overworld, DimensionId::the_nether, DimensionId::the_end};
    constexpr std::string_view names[]{"overworld", "the_nether", "the_end"};
    for (const auto version : versions) {
        Machine m(version, pack);
        m.step({ticket(13, {}, 1)}, DimensionId::the_nether);
        m.step({ticket(14, {}, 1)}, DimensionId::the_end);
        m.step();
        const auto drawn = [&](const std::vector<std::size_t>& order, std::size_t reset) {
            m.step({m.run(std::format("execute in {} run random reset p:pair 11 false false", names[reset]))});
            std::vector<std::vector<ItemStack>> found;
            for (const auto at : order) {
                m.step({m.run(std::format("execute in {} run setblock 4 70 4 air", names[at]))});
                m.step({m.run(std::format("execute in {} run setblock 4 70 4 chest{{LootTable:\"p:pair\"}}", names[at]))});
                const auto after = m.step({m.run(std::format("execute in {} if items block 4 70 4 container.* *", names[at]))});
                const auto* box = block_entity_at(after, place, turns[at]);
                require(box && !box->loot, std::format("{} {} is opened", version, names[at]));
                found.push_back(box->slots);
                for (const auto level : {DimensionId::the_nether, DimensionId::the_end})
                    require(after.level(level).sequences.empty(), "no sequence of its own");
            }
            return found;
        };
        const auto alone = drawn({0, 0, 0}, 0);
        require(alone[0] != alone[1] && alone[1] != alone[2], "three different openings");
        require(drawn({0, 1, 2}, 1) == alone && drawn({2, 1, 0}, 2) == alone, std::format("{}: one sequence for all", version));
        m.kept("shared sequence", 1);
    }
}

CIRCUIT_TEST("a command places every kind of container with its items or its loot table") {
    Pack pack;
    pack.write("data/p/loot_table/pair.json", R"({"type":"minecraft:chest","pools":[]})");
    struct Kind {
        std::string_view block;
        std::size_t size;
        bool sealed;
    };
    for (const auto version : versions) {
        Machine m(version, pack);
        for (const auto& [block, size, sealed] : {Kind{"chest", 27, true}, {"trapped_chest", 27, true}, {"barrel", 27, true},
                 {"hopper", 5, false}, // rolls its own table in its first turn
                 {"dispenser", 9, true}, {"dropper", 9, true}, {"shulker_box", 27, true}, {"red_shulker_box", 27, true}, {"furnace", 3, false},
                 {"brewing_stand", 5, false}, {"crafter", 9, false}}) {
            const auto label = std::format("{} {}", version, block);
            const BlockPos at{4, 64, 4};
            m.step({m.run("setblock 4 64 4 air")});
            m.step({m.run(std::format("setblock 4 64 4 {}{{Items:[{{Slot:1b,id:\"stick\",count:3}}]}}", block))});
            const auto filled = m.step();
            const auto* box = block_entity_at(filled, at);
            require(box && box->slots.size() == size && box->slots[1] == ItemStack{circuit::gameplay::items::stick, 3}, label + " with items");
            if (!sealed) continue;
            m.step({m.run("setblock 4 64 4 air")});
            m.step({m.run(std::format("setblock 4 64 4 {}{{LootTable:\"p:pair\",LootTableSeed:5L}}", block))});
            const auto closed = m.step();
            box = block_entity_at(closed, at);
            require(box && box->loot.key == "p:pair" && box->loot.seed == 5, label + " with a table");
        }
    }
}
} // namespace
