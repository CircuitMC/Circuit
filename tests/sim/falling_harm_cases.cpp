// SPDX-License-Identifier: AGPL-3.0-only
// What falling anvils and stalactites do to a creature below. The health left
// is what an iron golem and a zombie in a diamond helmet had on the official
// servers, at normal difficulty with nothing else near (console recordings
// hurt-1.21.4 and hurt-1.21.8: a block set `gap` cells above the third cell
// over the floor, on which the creature stands).
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <array>
#include <cmath>
#include <span>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
namespace registry = circuit::gameplay::registry;
constexpr auto level = DimensionId::overworld;

std::uint32_t named(std::string_view release, std::string_view block, std::initializer_list<registry::Property> properties = {}) {
    const auto id = registry::find_block(release, block).value();
    auto all = registry::properties(registry::block(id).default_state);
    for (auto& [name, value] : all)
        for (const auto& [key, wanted] : properties)
            if (name == key) value = wanted;
    const auto state = registry::state_of(id, all).value();
    return BlockState::registered(state).raw();
}

struct Shaft {
    const VersionBundle& bundle;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;
    explicit Shaft(std::string_view game, const std::function<void(Entity&)>& arm, EntityKind kind)
        : bundle(**BundleRegistry::select_for_replay(game, portal_rules)) {
        WorldDump seed;
        seed.entity_namespace = circuit::entity::Uuid{71, 5};
        seed.next_entity_id = 1;
        open(seed);
        step({ticket(11, {0, 0}, 0), SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0}, SetDifficulty{2}});
        step({SetBlock{{8, 64, 8}, blocks::stone().raw(), std::nullopt}}); // once the chunk is there
        require(strict->block(level, {8, 64, 8}) == blocks::stone(), "a floor");
        auto state = strict->dump();
        auto& e = state.level(level).entities.emplace_back(kind);
        e.position = {8.5, 65., 8.5};
        e.seeded = true;
        e.assign_spawn_id({state.next_entity_id++});
        e.uuid = {12, e.id.value};
        arm(e);
        open(state);
    }
    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 41, {}, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, {}, &state);
    }
    void step(std::vector<CommandBody> input = {}) {
        const auto actions = admit(std::move(input));
        strict->advance(actions);
        oracle->advance(actions);
        require(strict->dump() == oracle->dump() && strict->trace() == oracle->trace(), "the oracle hurts the same creatures");
    }
    float health(EntityKind kind) const {
        const auto state = strict->dump();
        const circuit::storage::Checkpoint image{std::string(bundle.id), std::string(bundle.rules->id), 41, state, {}};
        const auto back = circuit::storage::decode_checkpoint(circuit::storage::encode_checkpoint(image));
        require(back && *back == image, back ? "a hurt creature comes back from its checkpoint" : back.error());
        for (const auto& e : state.overworld().entities)
            if (e.kind == kind) return e.undead_family() ? e.undead().health : e.mob().health;
        return 0;
    }
};

float golem(std::string_view game, std::string_view block, int gap, int length = 1) {
    Shaft shaft(game, [](Entity& e) { e.mob().no_ai = true; }, EntityKind::iron_golem);
    const std::string_view release = shaft.bundle.schema.content_release;
    const int low = 67 + gap;
    if (block != "pointed_dripstone") shaft.step({SetBlock{{8, low, 8}, named(release, block), std::nullopt}});
    else {
        std::vector<CommandBody> pieces{SetBlock{{8, low + length, 8}, blocks::stone().raw(), std::nullopt}};
        for (int i = length - 1; i >= 0; --i)
            pieces.push_back(SetBlock{{8, low + i, 8}, named(release, block, {{"vertical_direction", "down"},
                {"thickness", i == 0 ? "tip" : i == 1 ? "frustum" : i == length - 1 ? "base" : "middle"}}), std::nullopt});
        shaft.step(std::move(pieces));
        shaft.step();
        shaft.step({SetBlock{{8, low + length, 8}, blocks::air().raw(), std::nullopt}});
    }
    for (int t = 0; t < 70; ++t) shaft.step();
    return shaft.health(EntityKind::iron_golem);
}

// At night, so that nothing else hurts the zombie or its helmet.
float zombie(std::string_view game, int gap) {
    Shaft shaft(game, [](Entity& e) {
        auto& z = e.undead();
        z.no_ai = true;
        auto gear = z.loadout.get();
        gear.equipment[static_cast<std::size_t>(equipment::Slot::head)] = {items::by_name("minecraft:diamond_helmet").value(), 1};
        require(z.loadout.set(std::move(gear)), "a zombie wears a helmet");
    }, EntityKind::zombie);
    shaft.step({SetDayTime{18'000}, SetBlock{{8, 67 + gap, 8}, named(shaft.bundle.schema.content_release, "anvil"), std::nullopt}});
    for (int t = 0; t < 70; ++t) shaft.step();
    return shaft.health(EntityKind::zombie);
}

CIRCUIT_TEST("falling anvils and stalactites hurt what they land on as on both official servers") {
    constexpr std::array<float, 24> anvil_4{96, 94, 92, 90, 88, 86, 84, 82, 80, 78, 76, 74, 72, 70, 68, 66, 64, 62, 60, 60, 60, 60, 60, 60};
    constexpr std::array<float, 24> anvil_8{96, 94, 92, 90, 88, 84, 84, 82, 78, 76, 74, 72, 70, 70, 66, 64, 62, 60, 60, 60, 60, 60, 60, 60};
    for (const auto& [game, table] : {std::pair{"java-1.21.4", &anvil_4}, std::pair{"java-1.21.8", &anvil_8}}) {
        for (std::size_t i = 0; i < table->size(); ++i) {
            const auto left = golem(game, "anvil", static_cast<int>(i) + 1);
            require(left == (*table)[i], std::format("{}: an anvil over {} cells leaves {}, not {}", game, i + 1, left, (*table)[i]));
        }
        require(golem(game, "chipped_anvil", 3) == 92 && golem(game, "chipped_anvil", 10) == (*table)[9], "a chipped anvil weighs the same");
        require(golem(game, "sand", 3) == 100 && golem(game, "sand", 10) == 100, "sand hurts nothing");
        for (const int length : {1, 2, 3, 5})
            for (const auto& [gap, left] : {std::pair{1, 88.F}, {2, 82.F}, {3, 76.F}, {4, 70.F}, {6, 60.F}, {12, 60.F}}) {
                const auto got = golem(game, "pointed_dripstone", gap, length);
                require(got == left, std::format("{}: {} pieces over {} cells leave {}, not {}", game, length, gap, got, left));
            }
    }
}

CIRCUIT_TEST("a helmet takes a quarter off a falling anvil's harm as on both official servers") {
    // Of 100 health there: 94.624 on both, and 89.92 on 1.21.4 but 88.48 on 1.21.8.
    for (const auto& [game, far] : {std::pair{"java-1.21.4", 10.08F}, std::pair{"java-1.21.8", 11.52F}}) {
        const auto near_left = zombie(game, 3), far_left = zombie(game, 6);
        require(std::abs(near_left - (20 - 5.376F)) < 1e-3F && std::abs(far_left - (20 - far)) < 1e-3F,
                std::format("{}: a helmeted zombie keeps {} and {}", game, near_left, far_left));
    }
}
} // namespace
