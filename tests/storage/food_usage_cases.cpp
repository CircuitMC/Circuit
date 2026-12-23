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
#include <stdexcept>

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
    bool keep_inventory{};
    enum class Path { plain, components, resolved } path{Path::resolved};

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
        const ConsumeItem use{key, offhand_slot, held, creative, {1.5, 2.62, 1.5},
                              path == Path::components, path == Path::resolved};
        // A death drop needs a column that is already resident when the
        // use executes. A ticket submitted on that tick settles later.
        Admissions admit;
        const auto load = admit({ticket(1, {}, 0)});
        oracle->advance(load);
        strict->advance(load);
        server->advance(load);
        const TickInput frame{2, admit({SetGameRule{"naturalRegeneration", 0},
                                        SetGameRule{"keepInventory", keep_inventory ? 1 : 0},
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

CIRCUIT_TEST("resolved item levels precede actions, survive replay and never change legacy commands") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Meal meal(id);
        const auto potion = static_cast<std::uint16_t>(meal.bundle.protocol == 769 ? 41 : 42);
        const auto patch = ComponentPatch::make(meal.bundle.protocol, {{potion, std::vector<std::byte>(4)}}, {}, {});
        meal.held = {items::milk_bucket, 1, 0, patch};
        meal.result.remainder = {items::bucket, 1};
        meal.result.special = food::Special::clear_effects;
        meal.result.component_effects = food::ApplyEffects{{{0, {1, 50}}, {6, {0, 1}}}};
        meal.result.instant_potion = true;
        const auto drank = meal.eat().players.front();
        require(drank.avatar->living.effects.empty() && drank.avatar->living.health == 14.f &&
                drank.slots[offhand_slot] == ItemStack{items::bucket, 1}, "instant harm precedes milk's clear");
        meal.result.component_effects->effects = {{6, {0, 1}}, {5, {0, 1}}};
        require(meal.eat().players.front().avatar->living.health == 18.f, "heal follows harm");
        meal.result.component_effects->effects = {{5, {0, 1}}, {6, {0, 1}}};
        require(meal.eat().players.front().avatar->living.health == 14.f, "harm follows capped healing");
        meal.result.component_effects->effects = {{22, {2, 1}}};
        require(meal.eat(10).players.front().avatar->food == 13, "instant saturation precedes clear");
        meal.result.instant_potion = false;
        meal.result.special = food::Special::potion;
        meal.result.component_effects->effects = {{0, {1, 50}}};
        meal.data->item_effects_of = [](const ItemStack&) {
            return GameData::ItemEffects{{2, {0, 80}}};
        };
        meal.result.actions = {food::RemoveEffects{{0}}};
        require(meal.eat().players.front().avatar->living.effects.empty(), "remove after levels, no second lookup");
        meal.result.actions.clear();
        meal.result.component_effects->effects.clear();
        require(meal.eat().players.front().avatar->living.effects.empty(), "removed levels stay removed");
        meal.held = {items::potion, 1, 0, patch};
        meal.data->consumption_of = [](const ItemStack&) -> std::optional<food::Use> {
            throw std::runtime_error("historical consumption must not consult the new resolver");
        };
        meal.path = Meal::Path::components;
        require(meal.eat().players.front().avatar->living.effects ==
                std::vector<effects::Effect>{{2, {{0, 79}}}}, "tag 57 still uses its own callback");
        meal.path = Meal::Path::plain;
        require(meal.eat().players.front().avatar->living.effects.empty(), "tag 42 applies no extra levels");
        meal.path = Meal::Path::resolved;
        meal.data->consumption_of = [](const ItemStack&) { return std::optional<food::Use>{}; };
        meal.held = {items::stone, 2, 0, ComponentPatch::make(meal.bundle.protocol, {},
            {static_cast<std::uint16_t>(meal.bundle.protocol == 769 ? 22 : 21)}, {})};
        const auto refused = meal.eat().players.front();
        require(refused.slots[offhand_slot] == meal.held && refused.avatar->living.effects.empty(),
                "an unresolved use cannot spend the stack or run the fallback callback");
    }
}

CIRCUIT_TEST("lethal potion consumption accounts for the spent item and remainder only once across respawn") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        for (const bool keep : {false, true}) {
            for (const bool multiple : {false, true}) {
                Meal meal(id);
                meal.keep_inventory = keep;
                meal.result.instant_potion = true;
                meal.result.component_effects = food::ApplyEffects{{{6, {3, 1}}}};
                if (multiple) {
                    meal.held.item = items::stone;
                    meal.held.count = 2;
                    meal.result.remainder = {items::bowl, 1};
                } else {
                    meal.held.item = items::potion;
                    meal.result.remainder = {items::glass_bottle, 1};
                }
                const auto after = meal.eat();
                const auto& level = after.overworld();
                const auto& player = after.players.front();
                require(player.avatar->living.dead && player.avatar->living.health == 0 && level.presences.empty(),
                        "one death, no pending presence");
                decltype(player.slots) expected{};
                auto remaining = meal.held;
                remaining.count = 1;
                if (keep) {
                    expected[offhand_slot] = multiple ? remaining : meal.result.remainder;
                    if (multiple) expected[hotbar_first] = meal.result.remainder;
                    require(level.entities.empty() && player.slots == expected, "retain the remainder exactly once");
                } else {
                    require(player.slots == expected && level.entities.size() == (multiple ? 1u : 0u) &&
                            (!multiple || level.entities.front().item().stack == remaining), "only the unspent stack drops");
                }
                const storage::Checkpoint checkpoint{id, std::string(portal_rules), 7, after, {}};
                const auto saved = storage::decode_checkpoint(storage::encode_checkpoint(checkpoint),
                                                              {.expected_entity_namespace = ns}).value();
                runtime::EngineOptions options;
                options.overworld_floor_y = 0;
                options.data = meal.data;
                auto strict = runtime::strict_engine_factory()(meal.bundle, 7, options, &saved.state);
                auto oracle = circuit::oracle::oracle_engine_factory()(meal.bundle, 7, options, &after);
                auto server = runtime::server_engine_factory()(meal.bundle, 7, options, &saved.state);
                const auto frame = Admissions{}({PlayerRespawn{key, at}});
                strict->advance(frame);
                oracle->advance(frame);
                server->advance(frame);
                const auto restored = strict->dump();
                require(restored == oracle->dump() && restored == server->dump() &&
                        !restored.players.front().avatar->living.dead && restored.players.front().slots == player.slots &&
                        restored.overworld().entities.size() == level.entities.size(), "a restored death cannot duplicate drops");
            }
        }
    }
}



CIRCUIT_TEST("death protection on the lethal drink accounts for the used item and its remainder") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (auto count : {1, 2, 3, 4}) {
        Meal meal(id);
        meal.result.instant_potion = true;
        meal.result.component_effects = food::ApplyEffects{{{6, {3, 1}}}};
        meal.result.remainder = {items::bowl, 1};
        meal.held.item = items::stone;
        meal.held.count = count;
        meal.data->death_protection_of = [&](const ItemStack& stack) {
            require(stack == meal.held, "resolve the item in use");
            return GameData::DeathProtection{};
        };
        const auto after = meal.eat();
        const auto& player = after.players.front();
        require(player.avatar->living.health == 1 && !player.avatar->living.dead && !player.avatar->last_death &&
                after.overworld().entities.empty(), "no death drop");
        if (count <= 2) {
            require(player.slots[offhand_slot] == meal.result.remainder && player.slots[hotbar_first].empty(),
                    "the empty hand receives the bowl");
        } else {
            auto expected = meal.held;
            expected.count -= 2;
            require(player.slots[offhand_slot] == expected && player.slots[hotbar_first] == meal.result.remainder,
                    "surplus stays in the using hand and a free slot gets the bowl");
        }
    }
}
} // namespace
