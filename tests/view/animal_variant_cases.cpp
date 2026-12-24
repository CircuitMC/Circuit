// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <algorithm>
#include <array>

namespace circuit::test::avatar {
namespace {
// 1.21.8 NoAI command births in plains, desert and snowy plains. The
// initial bundle is repeated once. A returning camera gets one copy.
void expect_herd(Host& h, int variant, int repeats, bool fixed = true) {
    const auto frames = h.selected({h.packet("add_entity"), h.packet("set_entity_data")});
    const bool modern = h.bundle.protocol == 772;
    std::array<int, 3> ids{};
    for (const auto& frame : frames) {
        auto packet = protocol::open_packet(frame).value();
        if (packet.id != h.packet("add_entity")) continue;
        const auto id = packet.fields.varint().value();
        require(packet.fields.uuid().has_value(), "animal UUID");
        const auto kind = packet.fields.varint().value();
        const int i = kind == (modern ? 95 : 94) ? 0 : kind == 28 ? 1 : kind == 25 ? 2 : -1;
        require(i >= 0 && !ids.at(i) && packet.fields.f64() == 4.5 + 2 * i, "species at the recorded coordinate");
        ids.at(i) = id;
    }
    for (int i = 0; i < 3; ++i) {
        require(ids.at(i), "one member of each species");
        protocol::Writer data;
        data.varint(modern ? 0x5c : 0x5d).varint(ids.at(i));
        if (fixed) data.u8(5).varint(8).boolean(true);
        data.u8(9).varint(3).f32(i == 2 ? 4 : 10);
        if (fixed) data.u8(15).varint(0).u8(1);
        if (variant >= 0) data.u8(i == 0 ? 18 : 17).varint(i == 0 ? 27 : i == 1 ? 23 : 28).varint(variant);
        const auto expected = data.u8(0xff).take();
        require(std::ranges::count(frames, expected) == repeats, "exact variant metadata per observer");
    }
}

CIRCUIT_TEST("natural animal summons resolve missing and relative coordinates before admission") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 1, true, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        const auto first = h.queue.next_admission();
        h.command("summon cow");
        h.command("summon minecraft:pig ~4 ~ ~-2.75");
        h.command("summon chicken -4 0 7.25");
        h.sessions.process(h.network, h.out, *h.engine);
        const auto commands = h.queue.drain();
        const auto intent = [](AnimalSpecies species, Vec3 point) {
            return SpawnAnimal{.species = species, .position = point, .natural = true};
        };
        require(commands == std::vector<Command>{
                    {first, intent(AnimalSpecies::cow, spawn), level},
                    {first + 1, intent(AnimalSpecies::pig, {4.5, 0, -2.25}), level},
                    {first + 2, intent(AnimalSpecies::chicken, {-3.5, 0, 7.25}), level}},
                "relative positions do not receive the absolute half-block offset");
        const auto next = h.queue.next_admission();
        for (auto text : {"summon cow 0 0", "summon pig ~oops ~ ~", "summon chicken 1 5000 1",
                          "summon pig 0 0 0 {}", "summon cow 0 0 0 not_data", "summon sheep 0 0 0"}) {
            h.command(text);
            h.sessions.process(h.network, h.out, *h.engine);
            require(!h.queue.size() && h.queue.next_admission() == next, text);
        }
    }
}

CIRCUIT_TEST("natural animal summons project the resolved variant with ordinary movement and gravity") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool cold : {true, false}) {
        runtime::EngineFactory factory = [=](const VersionBundle& bundle, std::uint64_t seed,
                                              runtime::EngineOptions options, const WorldDump* state) {
            options.flat_biome = cold ? "minecraft:snowy_plains" : "minecraft:desert";
            return engine_under_test()(bundle, seed, options, state);
        };
        Host h(version, portal_rules, nullptr, 1, true, {}, false, 2, false, factory);
        h.join();
        h.tick();
        h.selected({});
        h.command("summon pig 4 0 4");
        h.command("summon minecraft:cow 6 0 4");
        h.command("summon chicken 8 0 4");
        h.tick();
        const int variant = h.bundle.protocol == 769 ? -1 : cold ? 0 : 2;
        expect_herd(h, variant, 2, false);
        const auto saved = h.engine->dump();
        Host back(version, portal_rules, &saved, 1, true, {}, false, 2, false, factory);
        back.join();
        back.tick();
        expect_herd(back, variant, 1, false);
    }
}

CIRCUIT_TEST("farm animal variants use their own tracked fields on birth and restored subscription") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto climate : {std::string_view{}, std::string_view{"temperate"}, std::string_view{"warm"},
                             std::string_view{"cold"}}) {
            Host h(version, portal_rules, nullptr, 1, true, {}, false, 2, false, engine_under_test());
            if (h.bundle.protocol == 769 && !climate.empty()) continue;
            h.join();
            h.tick();
            h.selected({});
            for (int i = 0; i < 3; ++i) {
                const std::string kind = i == 0 ? "pig" : i == 1 ? "cow" : "chicken";
                auto text = "summon " + kind + " " + std::to_string(4 + 2 * i) +
                            " 0 4 {NoAI:1b,NoGravity:1b,PersistenceRequired:1b";
                if (i == 2) text += ",EggLayTime:8200";
                if (!climate.empty()) text += ",variant:\"minecraft:" + std::string(climate) + "\"";
                h.command(text + "}");
            }
            h.tick();
            const auto variant = climate == "warm" ? 2 : climate == "cold" ? 0 : -1;
            expect_herd(h, variant, 2);
            h.tick();
            require(h.selected({h.packet("set_entity_data")}).empty(), "a stable variant does not repeat");
            const auto saved = h.engine->dump();
            Host back(version, portal_rules, &saved, 1, true, {}, false, 2, false, engine_under_test());
            back.join();
            back.tick();
            expect_herd(back, variant, 1);
        }
    }
}
} // namespace
} // namespace circuit::test::avatar
