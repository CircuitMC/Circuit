// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <algorithm>
#include <bit>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
constexpr PlayerKey owner{661, 12}, stranger{661, 13};
constexpr auto level = DimensionId::overworld;

struct Grant {
    const VersionBundle& bundle;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;
    explicit Grant(std::string_view id) : bundle(**BundleRegistry::select_for_replay(id, portal_rules)) {
        WorldDump initial;
        initial.entity_namespace = circuit::entity::Uuid{90, 4};
        initial.next_entity_id = 1;
        open(initial);
        step({ticket(9, {}, 1)});
        step({PlayerPresence{owner, {9.5, 64, 6.5}}, PlayerPresence{stranger, {9.5, 64, 6.5}}, PlayerMode{owner, 0}});
    }
    void open(const WorldDump& world) {
        strict = rt::strict_engine_factory()(bundle, 802, {}, &world);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 802, {}, &world);
        require(strict->dump() == oracle->dump(), "restore grant history");
    }
    WorldDump step(std::vector<CommandBody> body = {}) {
        const auto list = admit(std::move(body));
        strict->advance(list);
        oracle->advance(list);
        auto now = strict->dump();
        require(now == oracle->dump() && strict->trace() == oracle->trace() && strict->events() == oracle->events() &&
                strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(),
                "identical grant state, trace and dirty columns");
        return now;
    }
    std::vector<CommandBody> full() {
        std::vector<CommandBody> slots;
        for (std::uint8_t slot = 9; slot <= 44; ++slot) slots.emplace_back(SetPlayerSlot{owner, slot, {items::stone, 64}});
        return slots;
    }
};

CIRCUIT_TEST("give splits insertions into one-tick appearances and independent pickup sounds") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Grant g(id);
        const auto inputs = g.admit({PlayerGive{owner, {items::arrow, 1}, 65, 12983}});
        const auto prefix = g.strict->apply_command_prefix(inputs);
        require(prefix == g.oracle->apply_command_prefix(inputs), "frozen slot and event order");
        const auto grants = of_kind(prefix.events, TraceKind::player_give);
        require(grants.size() == 2, "one appearance per portion");
        const auto now = g.step({PickUp{stranger, {grants.front().a}, 36, true}});
        const auto& slots = now.players.at(0).slots;
        require(slots[36] == ItemStack{items::arrow, 64} && slots[37] == ItemStack{items::arrow, 1}, "merge order");
        circuit::entity::Uuid prior;
        for (const auto& grant : grants) {
            const auto appearance = g.strict->appearance(level, {grant.a});
            require(appearance && appearance == g.oracle->appearance(level, {grant.a}) && appearance->uuid != prior,
                    "matching transient identities");
            const auto& e = *appearance;
            prior = e.uuid;
            require(e.position == Vec3{9.5, 65.31999999284744, 6.5} && e.item().stack == ItemStack{items::arrow, 1} &&
                    !e.item_owner() && e.item().age == 5999 && e.item().pickup_delay == 32767 &&
                    e.item().fire == (g.bundle.protocol == 769 ? -1 : 0) && e.item().health == 5, "frozen grant image");
        }
        require(of_kind(g.strict->events(), TraceKind::player_give).size() == 2, "birth links are visible");
        const auto sounds = of_kind(g.strict->events(), TraceKind::give_feedback);
        require(sounds.size() == 2 && sounds[0].b != sounds[1].b && sounds[0].c == 64 && sounds[1].c == 1,
                "two pickup sounds");
        for (const auto& s : sounds) {
            const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(s.a));
            require(pitch >= 0.6f && pitch <= 3.4f, "sound pitch");
        }
        require(now.level(level).entities.empty() && now.players.at(1).slots[36].empty() &&
                of_kind(g.strict->trace(), TraceKind::command_rejected).size() == 1, "expire without collection");
    }
}

CIRCUIT_TEST("give stores a partial remainder for just the intended recipient even after a restart") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Grant g(id);
        auto commands = g.full();
        commands.emplace_back(SetPlayerSlot{owner, 36, {items::arrow, 39}});
        commands.emplace_back(PlayerGive{owner, {items::arrow, 1}, 50, 331, true});
        const auto now = g.step(std::move(commands));
        require(now.players.at(0).slots[36] == ItemStack{items::arrow, 64}, "fill the available room");
        const auto& e = now.level(level).entities.at(0);
        const auto born = g.strict->appearance(level, e.id);
        require(born && born == g.oracle->appearance(level, e.id) && born->item_owner() == owner &&
                born->item().stack == ItemStack{items::arrow, 25} && !born->item().age && !born->item().pickup_delay &&
                born->position == Vec3{9.5, 64.96999996900558, 6.5} && e.item().age == 1 && e.item_owner() == owner,
                "remainder and crouched origin");
        const auto feedback = of_kind(g.strict->events(), TraceKind::give_feedback);
        require(feedback.size() == 1 && !feedback.front().a && !feedback.front().b && feedback.front().c == 25,
                "no sound on overflow");
        g.open(now);
        const auto kept = g.step({PickUp{stranger, e.id, 36, true}});
        require(kept.level(level).entities.at(0).item_owner() == owner && kept.players.at(1).slots[36].empty() &&
                of_kind(g.strict->trace(), TraceKind::command_rejected).size() == 1, "no creative bypass");
        const auto taken = g.step({SetPlayerSlot{owner, 36, {}}, PickUp{owner, e.id, 36}});
        require(taken.level(level).entities.empty() && taken.players.at(0).slots[36] == ItemStack{items::arrow, 25},
                "intended player can collect");
    }
}

CIRCUIT_TEST("give preflights every birth and refuses an item-specific overflow before any write") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Grant g(id);
        const auto now = g.step({PlayerGive{owner, {items::bow, 1}, 101, 1}});
        require(now.players.at(0).slots[36].empty() && now.level(level).entities.empty() &&
                of_kind(g.strict->trace(), TraceKind::command_rejected).size() == 1, "too many unstackable items");
        auto scarce = now;
        scarce.next_entity_id = UINT64_MAX - 1;
        g.open(scarce);
        const auto refused = g.step({PlayerGive{owner, {items::arrow, 1}, 65, 40}});
        require(refused.next_entity_id == scarce.next_entity_id && refused.players.at(0).slots[36].empty() &&
                refused.level(level).entities.empty(), "second identity unavailable");
        g.open(now);
        auto commands = g.full();
        commands.emplace_back(PlayerGive{owner, {items::arrow, 1}, 6400, 807});
        const auto full = g.step(std::move(commands));
        const auto& drops = full.level(level).entities;
        require(drops.size() == 100 && std::ranges::all_of(drops, [](const Entity& e) {
            return e.item_owner() == owner && e.item().stack == ItemStack{items::arrow, 64};
        }), "all 100 stacks remain available");
    }
}
} // namespace
