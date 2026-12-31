// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/contracts/animal_health.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include "../../src/gameplay/village_site.hpp"
#include "../../src/gameplay/village_food.hpp"
#include "../../src/gameplay/village_trade.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/merchant.hpp>
#include <circuit/runtime/strict.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <tuple>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
constexpr PlayerKey player{17, 20};
constexpr Vec3 feet{56.5, 64., 8.5};
constexpr auto level = DimensionId::overworld;
constexpr std::array games{"java-1.21.4", "java-1.21.8"};

struct Field {
    const VersionBundle& bundle;
    rt::EngineOptions options;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;

    explicit Field(std::string_view game) : bundle(**BundleRegistry::select_for_replay(game, portal_rules)) {
        WorldDump seed;
        seed.entity_namespace = circuit::entity::Uuid{161, 83};
        seed.next_entity_id = 1;
        open(seed);
        step({ticket(11, {3, 0}, 0), SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0},
              SetGameRule{"doMobLoot", 0}, SetGameRule{"mobGriefing", 0}, SetDifficulty{2}});
    }
    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 41, options, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, options, &state);
        require(strict->dump() == oracle->dump(), "same actors at restart");
    }
    WorldDump step(std::vector<CommandBody> input = {}) {
        const auto actions = admit(std::move(input));
        strict->advance(actions);
        oracle->advance(actions);
        auto state = strict->dump();
        const auto reference = oracle->dump();
        require(state == reference && digest(state) == digest(reference) && strict->trace() == oracle->trace() &&
                strict->events() == oracle->events() && strict->changes() == oracle->changes() &&
                strict->persistence() == oracle->persistence(), "same resident actions, trace, digest and column writes");
        return state;
    }

    static Entity& resident(WorldDump& dump, Vec3 position = feet) {
        auto& e = dump.level(level).entities.emplace_back(EntityKind::villager);
        e.position = position;
        e.assign_spawn_id({dump.next_entity_id++});
        e.uuid = {12, e.id.value};
        e.seeded = true;
        e.own_random = LevelRandom(773).state();
        e.on_ground = true;
        e.edit_resident().can_pick_up = true;
        return e;
    }
};

namespace village = circuit::gameplay::detail::village;

CIRCUIT_TEST("a plains expert farmer keeps two distinct offers and their stew effects on restart") {
    Field field("java-1.21.4");
    SpawnResident farmer{.position = feet, .no_ai = true, .no_gravity = true};
    farmer.profile.data = {VillagerType::plains, Profession::farmer, 4, 300};
    const auto state = field.step({farmer});
    const auto& offers = state.overworld().entities.at(0).resident().profile.offers;
    require(offers.size() == 2 && offers[0].sell != offers[1].sell, "two different results");
    for (const auto& offer : offers) {
        require(offer.buy == ItemStack{items::emerald, 1} && offer.second.empty() && offer.max_uses == 12 &&
                offer.xp == 15 && offer.price_multiplier == .05f && offer.reward, "recorded price and reward");
        if (offer.sell == ItemStack{items::cake, 1}) continue;
        const auto& stack = offer.sell;
        require(stack.item == items::suspicious_stew && stack.count == 1 && stack.components.protocol() == 769 &&
                stack.components.added().size() == 1 && stack.components.added()[0].type == 42, "one flavored stew");
    }
    field.open(state);
    const auto resumed = field.step();
    require(resumed.overworld().entities.at(0).resident().profile.offers == offers, "same components and order");
}

CIRCUIT_TEST("trade rebalance resolves the local master book and a two-input armor offer once") {
    for (auto game : games) {
        Field field(game);
        auto data = std::make_shared<GameData>();
        data->trade_rebalance = true;
        data->trades.special[static_cast<unsigned>(VillagerType::swamp)].push_back({17, 1, true});
        data->trades.armor.emplace("minecraft:trades/snow_armorer_boots_4", std::pair{23u, 1});
        data->trades.armor.emplace("minecraft:trades/snow_armorer_helmet_4", std::pair{28u, 1});
        const auto protocol = field.bundle.protocol;
        data->with_enchantments = [protocol](const ComponentPatch&, bool stored, const auto& levels, bool, int)
                -> std::optional<ComponentPatch> {
            if (levels.size() != 1 || levels.front().second != 1) return {};
            const auto id = levels.front().first;
            if (stored ? id != 17 : (id != 23 && id != 28)) return {};
            return named(items::book, 1, std::to_string(id), 0, protocol).components;
        };
        field.options.data = data;
        field.open(field.strict->dump());
        SpawnResident source;
        source.no_ai = source.no_gravity = true;
        source.position = feet;
        source.profile.data = {VillagerType::swamp, Profession::librarian, 5};
        SpawnResident tailor = source;
        tailor.position.x += 2.;
        tailor.profile.data = {VillagerType::snow, Profession::armorer, 4};
        SpawnResident smith = source;
        smith.position.x -= 2.;
        smith.profile.data = {VillagerType::taiga, Profession::armorer, 4};
        const auto state = field.step({source, tailor, smith});
        const auto& sellers = state.overworld().entities;
        require(sellers.size() == 3, "spawn three different shops");
        const auto& catalog = sellers[0].resident().profile.offers;
        const auto book = std::ranges::find_if(catalog, [](const auto& r) { return r.sell.item == items::enchanted_book; });
        require(catalog.size() == 2 && book != catalog.end() && book->xp == 30 &&
                book->sell.components == named(items::book, 1, "17", 0, protocol).components &&
                book->second.item == items::book && book->buy.count >= 10 && book->buy.count <= 38 &&
                book->buy.count % 2 == 0, "a doubled master book shares the last tier with a name tag");
        const auto& armor = sellers[1].resident().profile.offers;
        require(armor.size() == 2 && armor.front().sell.item != armor.back().sell.item, "two snow armor providers");
        for (const auto& offer : armor) {
            const bool boots = offer.sell.item == items::iron_boots;
            require((boots || offer.sell.item == items::iron_helmet) && offer.buy.count == (boots ? 8 : 9) &&
                    offer.max_uses == 3 && offer.sell.components ==
                        named(items::book, 1, boots ? "23" : "28", 0, protocol).components, "equipment uses its named provider");
        }
        const auto& exchange = sellers[2].resident().profile.offers;
        require(exchange.size() == 2, "two exchanges");
        for (const auto& offer : exchange)
            require(offer.second.count == 1 && offer.buy.item == items::emerald && offer.sell.components.empty() &&
                    offer.second.item != offer.sell.item && offer.xp == 15, "a taiga exchange consumes a separate armor piece");
        field.open(state);
        const auto resumed = field.step();
        for (unsigned i = 0; i < sellers.size(); ++i)
            require(resumed.overworld().entities.at(i).resident().profile.offers == sellers[i].resident().profile.offers,
                    "quoted price and enchantments survive a restart");
    }
}

CIRCUIT_TEST("both resident registries map every workstation and reserve only bed heads") {
    for (auto game : games) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        constexpr std::array jobs{"blast_furnace", "smoker", "cartography_table", "brewing_stand",
            "composter", "barrel", "fletching_table", "cauldron", "lectern", "stonecutter",
            "loom", "smithing_table", "grindstone"};
        for (unsigned i=0; i<jobs.size(); ++i) {
            const auto id = registry::find_block(bundle.schema.content_release, jobs[i]).value();
            const auto block = BlockState::registered(registry::block(id).default_state);
            require(village::point_of_interest(block) &&
                    std::to_underlying(village::occupation(village::site_name(block))) == (i < 10 ? i+1 : i+2),
                    "workstation profession follows the block name");
        }
        for (bool head : {false, true}) {
            const auto bed = registry_block("red_bed", {{"facing","south"}, {"occupied","false"},
                                                         {"part",head ? "head" : "foot"}});
            require(village::point_of_interest(bed) == head, "one home per bed");
        }
        require(!village::point_of_interest(blocks::stone()), "stone is never a site");
    }
}

CIRCUIT_TEST("the table of village sites holds what the names say of every state") {
    std::size_t sites = 0;
    for (std::uint32_t s = 1; s <= registry::state_count(); ++s) {
        const auto state = BlockState::registered(s);
        sites += village::named_site(state);
        require(village::point_of_interest(state) == village::named_site(state), registry::notation(s).c_str());
    }
    require(sites > 200, "beds, bells and workstations");
    for (const auto& state : {blocks::composter(3), blocks::barrel(Direction::up), blocks::stone(), blocks::air()})
        require(village::point_of_interest(state) == village::named_site(state), "blocks with rules of their own");
}

CIRCUIT_TEST("resident food keeps excess nutrition and trading gossip is capped") {
    VillageState v;
    v.food = 1;
    v.inventory = {{items::wheat, 8}, {items::bread, 3}, {items::beetroot, 1}};
    require(village::provisions(v) == 14, "wheat is not edible until crafted");
    village::eat(v);
    require(v.food == 1 && v.inventory.size() == 2 && village::provisions(v) == 2, "spend twelve nutrition");
    village::gossip(v, player, GossipType::trading, 26);
    village::gossip(v, player, GossipType::major_negative, 25);
    require(village::reputation(v, player) == -100 && v.gossips.size() == 2, "weighted standing");
}

CIRCUIT_TEST("infection recovery is independent of NoAI and retains the offer and healer across restart") {
    for (auto game : games) {
        Field field(game);
        SpawnResident infected;
        infected.position = feet;
        infected.infected = infected.baby = infected.no_ai = infected.persistent = true;
        infected.profile.data = {VillagerType::taiga, Profession::cleric, 2, 41};
        infected.profile.offers.push_back({{items::emerald, 2}, {}, {items::bread, 1}});
        infected.tags = {"recover"};
        infected.curing = 3;
        infected.healer = player;
        auto state = field.step({place({56,63,8}, blocks::stone()), infected});
        require(state.overworld().entities.size() == 1, "infected actor created");
        for (int i = 0; i < 3 && state.overworld().entities.front().resident().curing > 1; ++i) state = field.step();
        const auto& old = state.overworld().entities.front();
        require(old.kind == EntityKind::zombie_villager && old.resident().curing == 1, "one turn left");
        const auto done = field.step();
        const auto& person = done.overworld().entities.at(0);
        require(done.overworld().entities.size() == 1 && person.kind == EntityKind::villager &&
                person.id != old.id && person.uuid != old.uuid && person.mob().no_ai &&
                person.resident().age == -24000 && person.resident().profile == infected.profile &&
                village::reputation(person.resident(), player) == 125, "recovered person and reputation");
        const auto events = field.strict->events();
        require(std::ranges::count(events, TraceKind::resident_conversion, &TraceRecord::kind) == 1, "one conversion");
        field.open(state);
        require(field.step() == done && field.strict->events() == events, "no reroll at recovery");
        require(field.step().overworld().entities.at(0).resident().age == -23999, "age advances without AI");
    }
}

CIRCUIT_TEST("a workstation has one owner and removing it releases an inexperienced worker") {
    for (auto game : games) {
        Field field(game);
        const BlockPos desk{56,64,9};
        auto base = field.step({place({56,63,8}, blocks::stone()), place({57,63,8}, blocks::stone()),
                                place({56,63,9}, blocks::stone()), place(desk, blocks::composter())});
        base.day_time = 3000;
        Field::resident(base);
        Field::resident(base, {57.5,64.,8.5});
        field.open(base);
        const auto near = field.step();
        const auto done = field.step();
        const auto& actors = done.overworld().entities;
        require(actors.size() == 2 && actors.front().resident().work == VillageSite{level, desk} &&
                actors.front().resident().profile.data.job == Profession::farmer &&
                !actors.back().resident().work && !actors.back().resident().potential_job, "single workstation ticket");
        field.open(near);
        require(field.step() == done, "the pending claim survives checkpoint restore");
        const auto broken = field.step({place(desk, blocks::air())});
        const auto& former = broken.overworld().entities.front().resident();
        require(!former.work && former.profile.data.job == Profession::none &&
                former.profile.offers.empty(), "no stale occupation");
    }
}

CIRCUIT_TEST("talking to an unemployed adult counts without opening a merchant screen") {
    for (auto game : games) {
        Field field(game);
        auto initial = field.step({PlayerPresence{player, feet}, PlayerMode{player, 0},
                                   place({56,63,8}, blocks::stone()), place({56,63,9}, blocks::stone())});
        auto& seller = Field::resident(initial, {56.5,64.,9.5});
        seller.mob().no_ai = seller.mob().silent = true;
        field.open(initial);
        const auto after = field.step({PlayerVisit{player, seller.id, 0}});
        const auto& customer = after.players.front();
        require(!customer.merchant.read().open() && after.overworld().entities.front().resident().refusal &&
                customer.statistics.get(StatisticKind::custom, "minecraft:talked_to_villager") == 1,
                "one conversation even when there is nothing to sell");
    }
}

CIRCUIT_TEST("a merchant reserves payment once, sells once, closes and rejects stale actions") {
    for (auto game : games) {
        Field field(game);
        auto initial = field.step({PlayerPresence{player, feet}, PlayerMode{player, 0},
                                   place({56,63,8}, blocks::stone()), place({56,63,9}, blocks::stone())});
        initial.players.at(0).slots[hotbar_first] = {items::emerald, 2};
        auto& seller = Field::resident(initial, {56.5,64.,9.5});
        seller.mob().no_ai = true;
        auto& profile = seller.edit_resident().profile;
        profile.data.job = Profession::cleric;
        profile.offers.push_back({{items::emerald, 2}, {}, {items::bread, 1}, 0, 1, 10, 0, 0, .05f, false});
        field.open(initial);
        const auto opened = field.step({PlayerVisit{player, seller.id, 0}});
        require(opened.players.front().merchant.read().target == seller.id, "server opens the merchant");
        using Action = PlayerMerchant::Action;
        const auto paid = field.step({PlayerMerchant{player, seller.id, Action::select}});
        require(paid.players.front().merchant.read().payment[0].count == 2 &&
                paid.players.front().slots[hotbar_first].empty(), "selection moves the price into escrow");
        const PlayerMerchant take{player, seller.id, Action::click, 0, 0, 1, 2};
        const auto done = field.step({take, PlayerMerchant{player, seller.id, Action::close}, take});
        const auto& inv = done.players.front();
        const auto& v = done.overworld().entities.front().resident();
        require(!inv.merchant.read().open() && v.profile.data.xp == 10 && v.profile.offers.front().uses == 1 &&
                std::ranges::count_if(inv.slots, [](const auto& s) { return s.item == items::bread && s.count == 1; }) == 1,
                "sold once despite a stale click");
        field.open(paid);
        require(field.step({take, PlayerMerchant{player, seller.id, Action::close}, take}) == done, "open window restart");
    }
}

CIRCUIT_TEST("a full inventory leaves both payments intact after the last complete shift-click sale") {
    using Action = PlayerMerchant::Action;
    for (auto game : games) {
        Field field(game);
        auto initial = field.step({PlayerPresence{player, feet}, PlayerMode{player, 0},
                                   place({56,63,8}, blocks::stone()), place({56,63,9}, blocks::stone())});
        auto& seller = Field::resident(initial, {56.5,64.,9.5});
        seller.mob().no_ai = true;
        auto& state = seller.edit_resident();
        state.profile.data.job = Profession::farmer;
        state.gossips.push_back({player, GossipType::trading, 8});
        state.profile.offers.push_back({{items::emerald, 4}, {items::wheat, 2}, {items::bread, 3},
                                        0, 4, 1, 5, 0, .25f, false});
        auto& slots = initial.players.front().slots;
        for (int i = 9; i < offhand_slot; ++i) slots[i] = {items::stone, 64};
        slots[9] = {items::bread, 60};
        slots[10] = {items::emerald, 32};
        slots[11] = {items::wheat, 4};
        field.open(initial);
        const auto paid = field.step({PlayerVisit{player, seller.id, 0}, PlayerMerchant{player, seller.id, Action::select},
                                      SetPlayerSlot{player, 10, {items::stone, 64}}, SetPlayerSlot{player, 11, {items::stone, 64}}});
        const auto& session = paid.players.front().merchant.read();
        const auto shown = circuit::gameplay::merchant::exchange(paid.overworld().entities.front().resident(), session);
        require(shown && session.standing == 8 && shown->first == 0, "a priced preview with both inputs");
        const PlayerMerchant take{player, seller.id, Action::click, 0, 0, 1, 2};
        const auto sold = field.step({take, take});
        const auto& customer = sold.players.front();
        const auto& left = customer.merchant.read().payment;
        require(customer.slots[9] == ItemStack{items::bread, 63} && customer.cursor.empty() &&
                sold.overworld().entities.front().resident().profile.offers.front().uses == 1 &&
                left[0].item == items::emerald && left[0].count + shown->quantity == 32 &&
                left[1] == ItemStack{items::wheat, 2}, "charge the preview once and roll back the partial result");
        field.open(paid);
        require(field.step({take, take}) == sold, "the same reservation and price after restart");
    }
}

CIRCUIT_TEST("a work visit clears only missed sales periods and measures daylight separately from the cooldown") {
    for (std::uint8_t visits = 0; visits <= 2; ++visits) {
        VillageState v;
        v.profile.data.job = Profession::farmer;
        v.restock = -17000;
        v.restocks = visits;
        v.profile.offers.push_back({{items::stone, 2}, {}, {items::emerald, 1}, 4, 4, 1, 5});
        v.profile.offers.push_back({{items::stone, 3}, {}, {items::emerald, 1}, 0, 3, 1, 2});
        village::restock(v, 300, 3000);
        const auto& a = v.profile.offers[0];
        const auto& b = v.profile.offers[1];
        constexpr int first[]{-3, 1, 9}, second[]{-4, -1, -1};
        require(v.restock == 300 && v.restocks == (visits == 2) && a.demand == first[visits] &&
                b.demand == second[visits] && !a.uses && !b.uses, "reprice each offer at rollover");
        village::restock(v, 603, 27000);
        constexpr int later[]{-11, -7, 5}, other[]{-10, -7, -4};
        require(v.restock == 603 && !v.restocks && a.demand == later[visits] && b.demand == other[visits],
                "advancing the solar day does not require another 12000 active ticks");
        v.profile.offers[0].uses = 1;
        village::restock(v, 910, 27000);
        v.profile.offers[0].uses = 2;
        village::restock(v, 3309, 27000);
        require(v.restocks == 1 && a.uses == 2, "one sale period still in progress");
        village::restock(v, 3311, 27000);
        require(v.restocks == 2 && !a.uses, "second visit after cooldown");
    }
}

CIRCUIT_TEST("matching eggs create independent resident infants before opening a trade or looking for a cure") {
    for (auto game : games) for (const auto sick : {false,true}) for (const auto young : {false,true}) {
        Field field(game);
        SpawnResident parent;
        parent.position = {56.5,64.,9.5};
        parent.no_ai = parent.no_gravity = true;
        parent.infected = sick;
        parent.baby = sick && young;
        parent.age = !sick && young ? -400 : 0;
        parent.profile.data = {VillagerType::snow, Profession::cleric, 3, 90};
        auto start = field.step({PlayerPresence{player,feet}, PlayerMode{player,0}, parent,
                                 place({56,63,8},blocks::stone()), place({56,63,9},blocks::stone())});
        const auto parent_id = start.overworld().entities.at(0).id;
        start.players.front().slots[hotbar_first] = {sick ? items::zombie_villager_spawn_egg : items::villager_spawn_egg, 2};
        field.open(start);
        const auto after = field.step({PlayerVisit{player, parent_id, 0}});
        const auto& family = after.overworld().entities;
        const auto& user = after.players.front();
        require(family.size() == 2 && family[0].kind == family[1].kind && family[0].id == parent_id &&
                family[0].uuid != family[1].uuid && family[0].resident().profile.data == parent.profile.data &&
                !user.merchant.read().open() && user.slots[hotbar_first].count == 1,
                "one egg consumed, no payment screen and no conversion");
        const auto& child = family.back();
        const auto& data = child.resident().profile.data;
        require(data.level == 1 && data.xp == 0 && child.resident().profile.offers.empty() &&
                (sick ? child.zombie().baby && (field.bundle.protocol == 769 || data.job == Profession::none) :
                        child.resident().age <= -23999 && data.job == Profession::none && child.resident().can_pick_up),
                "profession, experience and offers are not inherited");
    }
}

CIRCUIT_TEST("merchant drag, collection, resets and throws conserve the two inputs and never copy the preview") {
    using Action = PlayerMerchant::Action;
    for (auto game : games) {
        Field field(game);
        auto map = field.step({PlayerPresence{player,feet}, PlayerMode{player,0}, place({56,63,8},blocks::stone()),
                               place({56,63,9},blocks::stone())});
        auto& seller = Field::resident(map, {56.5,64.,9.5});
        const auto id = seller.id;
        seller.mob().no_ai = true;
        auto& catalog = seller.edit_resident().profile;
        catalog.data.job = Profession::farmer;
        catalog.offers.push_back({{items::emerald, 2}, {}, {items::bread, 3}, 0, 2, 1, 0, 0, 0.f, false});
        map.players.front().slots[hotbar_first] = {items::emerald, 4};
        field.open(map);
        const auto click = [&](std::int16_t slot, std::uint8_t mode, std::uint8_t button = 0) {
            return PlayerMerchant{player,id,Action::click,0,button,mode,slot};
        };
        const auto drag = field.step({PlayerVisit{player,id,0},click(30,0),click(-999,5),click(0,5,1),
                                      click(2,5,1),click(1,5,1)});
        require(drag.players.front().drag_slots == std::vector<std::int16_t>{0,1},
                "the result cannot accept a drag");
        const auto divided = field.step({click(-999,5,2)});
        const auto& pair = divided.players.front().merchant.read().payment;
        require(pair[0].count == 2 && pair[1].count == 2 && divided.players.front().cursor.empty(), "even split");
        field.open(drag);
        require(field.step({click(-999,5,2)}) == divided, "resume distribution from the recorded slots");
        const auto collect = field.step({click(1,0),click(31,6)});
        require(collect.players.front().cursor == ItemStack{items::emerald,4} &&
                collect.players.front().merchant.read().payment == std::array<ItemStack,2>{},
                "double click collects payment but never the result");
        const auto paid = field.step({click(0,0),click(2,3,2)});
        require(paid.players.front().merchant.read().payment[0].count == 4 && paid.players.front().cursor.empty(),
                "no creative clone in survival");
        const auto count = [](const WorldDump& d, auto item) {
            unsigned n{};
            for (const auto& stack : d.players.front().slots) if (stack.item == item) n += stack.count;
            for (const auto& e : d.overworld().entities)
                if (e.kind == EntityKind::item && e.item().stack.item == item) n += e.item().stack.count;
            return n;
        };
        const auto thrown = field.step({click(2,4,1)});
        require(count(thrown, items::bread) == 6 && count(thrown, items::emerald) == 0 &&
                thrown.overworld().entities.front().resident().profile.offers.front().uses == 2,
                "control throw debits once per complete sale");
        for (int scenario = 0; scenario < 4; ++scenario) {
            auto saved = paid;
            std::vector<CommandBody> actions;
            if (scenario == 0) saved.level(level).entities.clear();
            if (scenario == 1) actions.push_back(PlayerPresence{player,{62.5,64.,2.5}});
            if (scenario == 2) actions.push_back(PlayerPresence{player,{},false,false});
            if (scenario == 3) actions.push_back(PlayerMode{player,3});
            field.open(saved);
            const auto closed = field.step(std::move(actions));
            require(!closed.players.front().merchant.read().open() && count(closed,items::emerald) == 4 &&
                    count(closed,items::bread) == 0, "lost seller, range, logout or spectator mode releases payment");
            const auto delayed = field.step({click(2,0),PlayerMerchant{player,id,Action::close}});
            require(count(delayed,items::emerald) == 4 && count(delayed,items::bread) == 0, "no stale debit or second refund");
        }
    }
}
} // namespace
