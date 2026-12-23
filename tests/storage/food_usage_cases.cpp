// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <limits>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;
namespace storage = circuit::storage;

constexpr circuit::entity::Uuid ns{403, 419};
constexpr PlayerKey key{2, 9};
constexpr Vec3 at{1.5, 1, 1.5};

struct Meal {
    const char* release;
    const VersionBundle& bundle;
    std::shared_ptr<GameData> data = std::make_shared<GameData>();
    ItemStack held;
    food::Use result;

    explicit Meal(const char* id)
        : release(id), bundle(**BundleRegistry::select_for_replay(id, portal_rules)) {
        const std::uint16_t type = bundle.protocol == 769 ? 21 : 20;
        held = {items::apple, 1, 0, ComponentPatch::make(bundle.protocol, {}, {type}, {})};
        result.modified = true;
        data->consumption_of = [this](const ItemStack& actual) {
            require(actual == held, "resolve the current stack");
            return result;
        };
    }

    WorldDump eat(int hunger = 20, bool creative = false, bool fill = false, bool stale = false, bool merge = false) const {
        storage::Checkpoint checkpoint{release, std::string(portal_rules), 7, {}, {}};
        auto& world = checkpoint.state;
        world.entity_namespace = ns;
        world.next_entity_id = 1;
        auto& player = world.players.emplace_back();
        player.player = key;
        auto& avatar = player.avatar.emplace();
        avatar.position = at;
        avatar.game_mode = creative ? 1 : 0;
        avatar.food = hunger;
        if (fill) for (int i = 9; i <= 44; ++i) player.slots[i] = {items::stone, 64};
        if (merge) {
            player.slots[36] = result.remainder;
            player.slots[40] = result.remainder;
        }
        player.slots[offhand_slot] = stale ? ItemStack{items::apple, 1} : held;
        const auto before = storage::decode_checkpoint(storage::encode_checkpoint(checkpoint),
                                                       {.expected_entity_namespace = ns}).value();
        runtime::EngineOptions options;
        options.overworld_floor_y = 0;
        options.data = data;
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, options, &world);
        auto strict = runtime::strict_engine_factory()(bundle, 7, options, &before.state);
        auto server = runtime::server_engine_factory()(bundle, 7, options, &world);
        const ConsumeItem use{key, offhand_slot, held, creative, {1.5, 2.62, 1.5}, false, true};
        const TickInput frame{1, Admissions{}({ticket(1, {}, 0), SetGameRule{"naturalRegeneration", 0},
                                              PlayerPresence{key, at, false, true, 4}, use})};
        const auto restored = decode_tick_input(encode_tick_input(frame)).value();
        oracle->advance(frame.commands);
        strict->advance(restored.commands);
        server->advance(frame.commands);
        checkpoint.state = oracle->dump();
        require(strict->dump() == checkpoint.state && server->dump() == checkpoint.state &&
                strict->trace() == oracle->trace() && strict->events() == oracle->events() &&
                strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence() &&
                server->events() == strict->events(), "resolved consumption after replay");
        require(storage::decode_checkpoint(storage::encode_checkpoint(checkpoint),
                                           {.expected_entity_namespace = ns}) == checkpoint, "consumption checkpoint");
        return checkpoint.state;
    }
};

CIRCUIT_TEST("resolved food checks hunger independently of nutrition and applies a bounded saturation gain") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Meal meal(id);
        meal.result.food = true;
        meal.result.saturation = 6;
        const auto full = meal.eat().players.front();
        require(full.slots[offhand_slot] == meal.held && full.avatar->saturation == 5, "zero nutrition still needs hunger");
        const auto hungry = meal.eat(9).players.front();
        require(hungry.slots[offhand_slot].empty() && hungry.avatar->food == 9 &&
                hungry.avatar->saturation == 9, "cap at actual hunger");
        meal.result.always = true;
        const auto snack = meal.eat().players.front();
        require(snack.slots[offhand_slot].empty() && snack.avatar->saturation == 11, "always edible at full hunger");
        meal.result.nutrition = std::numeric_limits<std::int32_t>::max();
        require(meal.eat(12).players.front().avatar->food == 20, "wide nutrition caps without signed overflow");
        meal.result.saturation = -6;
        const auto invalid = meal.eat(14).players.front();
        require(invalid.slots[offhand_slot] == meal.held && invalid.avatar->food == 14, "no unsavable negative saturation");
    }
}

CIRCUIT_TEST("resolved consumption keeps complete remainders in hand, in inventory or as a drop") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Meal meal(id);
        const auto left = named(items::bowl, 2, "cup", 0, meal.bundle.protocol);
        meal.result.remainder = left;
        const auto hand = meal.eat().players.front();
        require(hand.slots[offhand_slot] == left && hand.avatar->saturation == 5, "no food and two named bowls");
        meal.held.count = 2;
        const auto bag = meal.eat().players.front();
        require(bag.slots[36] == left && bag.slots[offhand_slot].count == 1 &&
                bag.slots[offhand_slot].same_kind(meal.held), "first free hotbar slot");
        const auto merged = meal.eat(20, false, false, false, true).players.front();
        require(merged.slots[36] == left && merged.slots[40].count == 4 && merged.slots[40].same_kind(left),
                "merge into the selected stack before the first hotbar stack");
        const auto drop = meal.eat(20, false, true);
        const auto& entities = drop.overworld().entities;
        require(entities.size() == 1 && entities.front().item().stack == left &&
                drop.players.front().slots[offhand_slot].count == 1, "drop the full remainder");
        const auto creative = meal.eat(20, true).players.front();
        require(creative.slots[40].empty() && creative.slots[offhand_slot] == meal.held, "creative keeps its hand");
    }
}

CIRCUIT_TEST("resolved consumption refuses stale or missing inputs before changing a player") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Meal meal(id);
        const auto stale = meal.eat(20, false, false, true).players.front();
        require(stale.slots[offhand_slot] == ItemStack{items::apple, 1}, "same item with different components");
        meal.result.special = food::Special::potion;
        require(meal.eat().players.front().slots[offhand_slot] == meal.held, "missing effects service");
        meal.data->item_effects_of = [](const ItemStack&) {
            return GameData::ItemEffects{{effects::id("speed").value(), {1, 20}}};
        };
        const auto used = meal.eat().players.front();
        require(used.slots[offhand_slot].empty() && used.avatar->living.effects.size() == 1, "apply effect once");
        meal.data->consumption_of = {};
        require(meal.eat().players.front().slots[offhand_slot] == meal.held, "missing consumption service");
    }
}
CIRCUIT_TEST("resolved actions run after item effects, in order and with one chance per group") {
    const auto speed = effects::id("speed").value();
    const auto haste = effects::id("haste").value();
    const food::ApplyEffects both{{{speed, {1, 40}}, {haste, {0, 120}}}};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Meal meal(id);
        meal.result.special = food::Special::stew;
        meal.data->item_effects_of = [=](const ItemStack&) { return GameData::ItemEffects{{speed, {2, 80}}}; };
        meal.result.actions = {food::ClearEffects{}};
        require(meal.eat().players.front().avatar->living.effects.empty(), "clear after stew");
        meal.result.actions = {food::ClearEffects{}, both, food::RemoveEffects{{speed}}};
        const auto removed = meal.eat().players.front();
        require(removed.avatar->living.effects == std::vector<effects::Effect>{{haste, {{0, 119}}}},
                "a later single removal leaves the other level");
        meal.result.actions = {food::RemoveEffects{{speed}}, both};
        require(meal.eat().players.front().avatar->living.effects.size() == 2, "add follows removal");
        const auto chance = [&](float probability) {
            auto group = both;
            group.probability = probability;
            meal.result.actions = {food::ClearEffects{}, group};
            return meal.eat().players.front().avatar->living.effects.size();
        };
        require(chance(0.f) == 0 && chance(1.f) == 2 && chance(0.5f) % 2 == 0, "one decision for both levels");
        meal.result.actions = {food::ClearEffects{}, food::ApplyEffects{{{speed, {1, -1}}, {haste, {0, -5}}}}};
        const auto forever = meal.eat().players.front();
        require(forever.avatar->living.effects == std::vector<effects::Effect>{{speed, {{1, -1}}}},
                "only the infinite duration stays active");
    }
}

} // namespace
