// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/data_command.hpp"
#include "../../src/view/resident_summon.hpp"
#include "../../src/view/village_label.hpp"
#include "../support/engine_under_test.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/gameplay/merchant.hpp>
#include <algorithm>

namespace circuit::test::avatar {
namespace {
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};

CIRCUIT_TEST("equipment metadata separates legacy saddles, stand limbs and nether age flags") {
    for (auto release : releases) {
        Host h(release, portal_rules);
        const auto packet = h.packet("set_entity_data");
        using Image = server::Wire::EquippedData;
        const auto bytes = [&] { return protocol::Writer{}.varint(packet).varint(7); };
        const auto encode = [&](const Image& state, const Image* before = nullptr) {
            return h.wire.player_data(7, {}, nullptr, {}, &state, before);
        };
        Image horse{GroundSpecies::horse};
        horse.flags = h.wire.protocol() == 769 ? 14 : 10;
        horse.variant = 773;
        horse.young = true;
        require(encode(horse) == bytes().u8(16).varint(8).boolean(true).u8(17).varint(0).u8(horse.flags)
                .u8(18).varint(1).varint(773).u8(255).take(), "young saddled horse");
        auto adult = horse;
        adult.young = false;
        require(encode(adult, &horse) == bytes().u8(16).varint(8).boolean(false).u8(255).take(),
                "unrelated mount fields stay clean");
        Image stand{GroundSpecies::armor_stand};
        stand.flags = 28;
        stand.pose[3] = {2.f, 17.f, -50.f};
        require(encode(stand) == bytes().u8(15).varint(0).u8(28).u8(19).varint(9)
                .f32(2).f32(17).f32(-50).u8(255).take(), "marker stand and right arm");
        Image camel{GroundSpecies::camel};
        camel.last_pose = -43;
        require(encode(camel) == bytes().u8(19).varint(2).varlong(-43).u8(255).take(), "signed camel pose tick");
        Image pig{GroundSpecies::piglin};
        pig.immune = pig.young = true;
        require(encode(pig) == bytes().u8(16).varint(8).boolean(true).u8(17).varint(8).boolean(true)
                .u8(255).take(), "baby piglin records immunity before age");
        Image helper{GroundSpecies::allay};
        helper.can_duplicate = false;
        require(encode(helper) == bytes().u8(17).varint(8).boolean(false).u8(255).take(), "duplication locked");
        auto invalid = false;
        try { (void)encode(pig, &horse); } catch (const std::invalid_argument&) { invalid = true; }
        require(invalid, "a changed species requires a fresh tracking bundle");
    }
}

CIRCUIT_TEST("villager metadata uses separate living and infected indices and never exposes XP") {
    for (auto release : releases) {
        Host h(release, portal_rules);
        const auto data = h.packet("set_entity_data");
        server::Wire::PlayerData fields{};
        fields.citizen = VillagerData{VillagerType::plains, Profession::cleric, 1, 8};
        fields.refusal = 40;
        const auto worker = protocol::Writer{}.varint(data).varint(7).u8(17).varint(1).varint(40)
            .u8(18).varint(19).varint(2).varint(4).varint(1).u8(255).take();
        require(h.wire.player_data(7, fields) == worker, "resident profession and refusal");
        fields = {};
        fields.curing = true;
        fields.infected = VillagerData{VillagerType::swamp, Profession::cleric, 3, 150};
        const auto patient = protocol::Writer{}.varint(data).varint(8).u8(19).varint(8).boolean(true)
            .u8(20).varint(19).varint(5).varint(4).varint(3).u8(255).take();
        require(h.wire.player_data(8, fields) == patient, "curing and infected profession");
        fields.child = false;
        bool invalid{};
        try { (void)h.wire.player_data(8, fields); } catch (const std::invalid_argument&) { invalid = true; }
        require(invalid, "incompatible actor metadata rejected");
    }
}

CIRCUIT_TEST("hero discounts lower the quoted cost once and accept exactly that payment") {
    using namespace gameplay;
    constexpr std::array counts{1,2,3,5,10,16,20,32,40,48,64};
    constexpr int saved[5][11]{
        {1,1,1,1,3,4,6,9,12,14,19}, {1,1,1,1,3,5,7,11,14,17,23},
        {1,1,1,2,4,6,8,13,17,20,27}, {1,1,1,2,4,7,9,15,19,23,31},
        {1,1,1,2,5,8,11,17,22,26,35}
    };
    VillageState seller;
    seller.profile.offers.push_back({{items::emerald, 1}, {}, {items::bread, 1}, 0, 8, 1, 0, 0, .25f});
    MerchantSession s;
    s.target = {1};
    auto& offer = seller.profile.offers.front();
    for (unsigned i = 0; i < 5; ++i) for (unsigned j = 0; j < counts.size(); ++j) {
        s.hero = i+1;
        offer.buy.count = counts[j];
        require(merchant::adjustment(offer, 0, s.hero) == -saved[i][j], "special price on the trade list");
        s.payment[0] = {items::emerald, static_cast<std::uint8_t>(std::max(1, counts[j]-saved[i][j]))};
        const auto deal = merchant::exchange(seller, s);
        require(deal && deal->quantity == s.payment[0].count, "settle at the shown cost with minimum one");
        --s.payment[0].count;
        require(!merchant::exchange(seller, s), "reject one fewer");
    }
    offer.buy.count = 32;
    require(merchant::adjustment(offer, 8, 1) == -11, "hero and gossip discounts stack");
}

CIRCUIT_TEST("merchant offers use count-first output and item-first cost, signed adjustment and sold-out flag") {
    for (auto release : releases) {
        Host h(release, portal_rules);
        VillageProfile profile;
        profile.data = {VillagerType::plains, Profession::cleric, 2, 41};
        profile.offers.push_back({{items::emerald, 2}, {items::paper, 1}, {items::bread, 3}, 4, 4, 5, -3, 1, .25f});
        const auto expected = protocol::Writer{}.varint(h.packet("merchant_offers")).varint(1).varint(1)
            .varint(h.item(items::emerald)).varint(2).varint(0)
            .varint(3).varint(h.item(items::bread)).varint(0).varint(0).boolean(true)
            .varint(h.item(items::paper)).varint(1).varint(0)
            .boolean(true).i32(4).i32(4).i32(5).i32(-1).f32(.25f).i32(-3)
            .varint(2).varint(41).boolean(true).boolean(true).take();
        const auto bytes = h.wire.merchant_offers(1, profile, 8, [&](const ItemStack& s) {
            return server::WireStack{h.item(s.item), s.count, s.damage, s.components};
        });
        require(bytes == expected, "cost predicates and stack payloads");
    }
}

CIRCUIT_TEST("only the trade experiment sends the local master book to the librarian's customer") {
    for (auto release : releases) {
        const auto& bundle = **BundleRegistry::select_for_replay(release, portal_rules);
        const auto* jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        for (bool trade : {false, true}) {
            auto loaded = trade ? server::load_experimental_server_data(bundle, {jar, {}}, "trade_rebalance")
                                : server::load_server_data(bundle, {jar, {}});
            require(loaded && loaded->game, loaded ? "missing gameplay data" : loaded.error());
            auto data = std::make_shared<server::ServerData>(std::move(*loaded));
            Host h(release, portal_rules, nullptr, 0, false, data, false, 2, false, engine_under_test());
            h.join();
            const auto peer = h.network.connect(bundle.protocol);
            h.network.admit({peer, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
            h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
            h.tick({SetDifficulty{2}});
            h.tick();
            h.selected({});
            SpawnResident seller;
            seller.no_ai = true;
            seller.position = {.5, 0., 2.5};
            seller.profile.data = {VillagerType::swamp, Profession::librarian, 5};
            h.tick({seller});
            const auto births = h.selected({h.packet("add_entity")});
            require(births.size() == 1, "master librarian in view");
            const auto number = protocol::open_packet(births.front()).value().fields.varint().value();
            h.input(h.play("interact").varint(number).varint(0).varint(0).boolean(false).take());
            h.tick();
            std::size_t read{};
            const auto list = h.packet("merchant_offers");
            const auto packets = h.selected({list});
            require(packets.size() == 1 && h.selected(peer->id(), read, {list}).empty(), "only the customer sees prices");
            auto in = protocol::open_packet(packets.front()).value().fields;
            const auto state = h.engine->dump();
            const auto& offers = state.overworld().entities.at(0).resident().profile.offers;
            require(in.varint() == 1 && in.varint() == static_cast<int>(offers.size()), "the whole shop");
            bool book{};
            for (const auto& offer : offers) {
                require(in.varint() == h.item(offer.buy.item) && in.varint() == offer.buy.count && in.varint() == 0 &&
                        in.varint() == offer.sell.count && in.varint() == h.item(offer.sell.item), "cost and result");
                const auto patch = h.wire.components().read(in, data->components).value().rest;
                require(patch == offer.sell.components && in.boolean() == !offer.second.empty(), "result and second input");
                if (offer.sell.item == items::enchanted_book) {
                    const auto& pool = data->game->trades.special[std::to_underlying(VillagerType::swamp)];
                    const auto levels = h.wire.components().enchantments_of(patch, true);
                    require(pool.size() == 1 && levels.size() == 1 && levels.front().first == pool.front().id &&
                            levels.front().second == pool.front().level, "stored enchantment uses the synchronized pool");
                    require(in.varint() == h.item(items::book) && in.varint() == 1 && in.varint() == 0, "one book");
                    book = true;
                }
                require(in.boolean() == false && in.i32() == offer.uses && in.i32() == offer.max_uses && in.i32() == offer.xp &&
                        in.i32() == 0 && in.f32() == offer.price_multiplier && in.i32() == offer.demand, "fresh quote");
            }
            require(book == trade && in.varint() == 5 && in.varint() == 0 && in.boolean() == true && in.boolean() == true &&
                    !in.remaining(), "only the selected pack adds the local master book");
        }
    }
}

CIRCUIT_TEST("a wandering trader advertises per-release stock without profession progress or restocking") {
    for (auto release : releases) {
        Host h(release, portal_rules, nullptr, 1, true, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick({SetDifficulty{2},SetDayTime{6000}});
        h.tick();
        h.selected({});
        SpawnGroundMob visitor{.species = GroundSpecies::wandering_trader, .position = {.5,0.,2.5},
                               .health = 20.f, .no_ai = true};
        visitor.equipment.emplace(EquipmentProfile::initial(visitor.species));
        h.tick({visitor});
        const auto births = h.selected({h.packet("add_entity")});
        require(births.size() == 1,"the travelling merchant is visible");
        const auto number = protocol::open_packet(births.front()).value().fields.varint().value();
        h.input(h.play("interact").varint(number).varint(0).varint(0).boolean(false).take());
        h.tick();
        const auto list = h.packet("merchant_offers");
        const auto packets = h.selected({h.packet("open_screen"),list});
        require(packets.size() == 2 && protocol::open_packet(packets.back())->id == list,"window and stock");
        auto contents = protocol::open_packet(packets.back()).value().fields;
        require(contents.varint() == 1 && contents.varint() == (h.bundle.protocol == 769 ? 6 : 9),
                "window number and trade count");
        const auto& bytes = packets.back();
        require(bytes.size() > 4 && bytes[bytes.size()-4] == std::byte{1} &&
                bytes[bytes.size()-3] == std::byte{} && bytes[bytes.size()-2] == std::byte{} && bytes.back() == std::byte{},
                "level one, zero progress, no level bar and no restock");
    }
}

CIRCUIT_TEST("interact opens the real seller, selection moves payment, closing returns unused items") {
    for (auto release : releases) {
        Host h(release, portal_rules, nullptr, 1, true, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick({SetDifficulty{2}});
        h.tick();
        h.selected({});
        SpawnResident worker;
        worker.no_ai = true;
        worker.position = {.5, 0., 2.5};
        worker.profile.data.job = Profession::cleric;
        worker.profile.offers.push_back({{items::emerald, 1}, {}, {items::bread, 1}, 0, 2, 1, 0, 0, 0.f, false});
        h.give(38, items::emerald, 3);
        h.tick({worker});
        const auto births = h.selected({h.packet("add_entity")});
        require(births.size() == 1, "one seller in view");
        const auto number = protocol::open_packet(births.front()).value().fields.varint().value();
        h.input(h.play("interact").varint(number).varint(0).varint(0).boolean(false).take());
        h.tick();
        const auto open = h.packet("open_screen"), slots = h.packet("container_set_content");
        const auto trades = h.packet("merchant_offers");
        const auto messages = h.selected({open, slots, trades});
        require(messages.size() == 3 && protocol::open_packet(messages[0])->id == open &&
                protocol::open_packet(messages[1])->id == slots && protocol::open_packet(messages[2])->id == trades,
                "open screen, initial contents, then offers");
        auto window = protocol::open_packet(messages.front()).value();
        const auto id = window.fields.varint().value();
        require(window.fields.varint() == 19, "merchant menu");
        h.input(h.play("select_trade").varint(0).take());
        h.tick();
        auto inv = h.engine->player(player).value();
        require(inv.merchant.read().payment.front().count == 3 && inv.slots[38].empty(), "payment reserved");
        h.input(h.play("container_close").varint(id).take());
        h.tick();
        inv = h.engine->player(player).value();
        require(!inv.merchant.read().open() && std::ranges::any_of(inv.slots, [](const auto& s) {
            return s.item == items::emerald && s.count == 3;
        }), "all payment returned");
    }
}

CIRCUIT_TEST("summoned villagers use the recorded pickup defaults unless given a flag") {
    for (auto release : releases) {
        Host h(release, portal_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.tick();
        h.command("summon villager 3 0 2");
        h.command(R"(summon villager 5 0 2 {Tags:["d_villager"]})");
        h.command("summon villager 7 0 2 {CanPickUpLoot:1b}");
        h.command("summon villager 9 0 2 {CanPickUpLoot:0b}");
        h.tick();
        const auto state = h.engine->dump();
        const auto& people = state.overworld().entities;
        require(people.size() == 4 && people[0].resident().can_pick_up && !people[1].resident().can_pick_up,
                "n_villager and d_villager in both official Anvil worlds");
        require(people[2].resident().can_pick_up && !people[3].resident().can_pick_up,
                "an explicit pickup flag wins");
    }
}

CIRCUIT_TEST("summoned villagers carry inventories, work memories and custom offers into the selected dimension") {
    for (auto release : releases) {
        Host h(release, portal_rules, nullptr, 1, true, {}, false, 2, false, engine_under_test());
        constexpr auto nether = DimensionId::the_nether;
        h.join();
        constexpr std::array<std::string_view,3> point{"2","64","3"};
        const auto parsed = view::resident_summon(h.bundle, h.wire, "zombie_villager", nether, {}, point, "{}");
        const auto bare = view::resident_summon(h.bundle, h.wire, "zombie_villager", nether, {}, point, {});
        require(parsed && !parsed->natural && parsed->random_job == (h.bundle.protocol == 769) &&
                bare && bare->natural, "only an unconfigured summon runs full natural preparation");
        h.queue.admit(ticket(909, {}, 0), nether).value();
        h.tick({SetDifficulty{2}});
        h.tick();
        h.selected({});
        for (const auto command : {
            "summon villager 1 0 2 {VillagerData:{level:0}}",
            "summon villager 1 0 2 {Offers:{Recipes:[{buy:{id:bread}}]}}",
            "summon villager 1 0 2 {Brain:{memories:{home:{value:{dimension:overworld,pos:[I;2,3]}}}}}",
            "summon villager 1 0 2 {Gossips:[{Value:5,Target:[I;0,0,0,0],Type:trading}]}",
            "summon villager 1 0 2 {Inventory:[{id:air,count:1}]}",
            "summon zombie_villager 1 0 2 {ConversionPlayer:[I;1,2,3,4]}",
            "summon zombie_villager 1 0 2 {Inventory:[{id:bread,count:1}]}"})
            h.command(command);
        h.tick();
        require(h.engine->dump().overworld().entities.empty(), "no partial summons");
        h.command("summon villager 3 0 2 {NoAI:1b,NoGravity:1b,FoodLevel:9b,Xp:22,"
                  "VillagerData:{type:snow,profession:cleric,level:2},"
                  "LastRestock:40L,RestocksToday:1,LastGossipDecay:32L,"
                  "Inventory:[{id:bread,count:4}],Gossips:[{Type:trading,Target:[I;0,7,0,1],Value:2}],"
                  "Brain:{memories:{home:{value:{dimension:\"minecraft:overworld\",pos:[I;-3,1,8]}},last_slept:{value:0L}}},"
                  "Offers:{Recipes:[{buy:{id:emerald,count:2},sell:{id:paper,count:3},uses:2,maxUses:4,"
                  "priceMultiplier:0.25f,specialPrice:-1,rewardExp:0b}]}}");
        h.command("execute in minecraft:the_nether run summon zombie_villager ~ ~60 ~ "
                  "{IsBaby:1b,NoAI:1b,NoGravity:1b,VillagerData:{profession:farmer},"
                  "Gossips:[{Type:major_positive,Target:[I;0,1,0,7],Value:20}]}");
        h.tick();
        const auto state = h.engine->dump();
        const auto& a = state.overworld().entities;
        const auto& b = state.level(nether).entities;
        require(a.size() == 1 && a.front().kind == gameplay::EntityKind::villager &&
                b.size() == 1 && b.front().kind == gameplay::EntityKind::zombie_villager &&
                b.front().zombie().baby && b.front().resident().profile.data.job == Profession::farmer &&
                b.front().resident().gossips.size() == 1, "separate worlds and forms");
        const auto& v = a.front().resident();
        require(v.profile.data == VillagerData{VillagerType::snow, Profession::cleric, 2, 22} &&
                v.inventory.size() == 1 && v.inventory.front() == ItemStack{items::bread,4} &&
                v.home == VillageSite{DimensionId::overworld, {-3,1,8}} && v.last_slept == 0 &&
                v.gossips.size() == 1 && v.gossips.front().target == PlayerKey{7,1} &&
                v.restock == 40 && v.decay == 32 && v.restocks == 1 && v.profile.offers.size() == 1,
                "scalar, item, memory and reputation data");
        const auto& trade = v.profile.offers.front();
        require(trade.uses == 2 && trade.max_uses == 4 && trade.price_multiplier == .25f &&
                !trade.reward && trade.special_price == -1 && trade.sell == ItemStack{items::paper,3},
                "custom offer terms");
        const auto& tables = *protocol::ContentTables::for_protocol(h.bundle.protocol);
        const server::BlockPalette palette{tables, *evidence::ContentMapping::for_game_version(h.bundle.schema.content_release)};
        const auto field = [&](const gameplay::Entity& entity, std::string_view key) {
            return view::entity_data_source(entity, key, h.bundle, tables, h.wire, palette).value();
        };
        const auto job = field(a.front(), "VillagerData"), offer = field(a.front(), "Offers");
        const auto cargo = field(a.front(), "Inventory"), brain = field(a.front(), "Brain");
        const auto patient = field(b.front(), "ConversionTime");
        require(job.find("VillagerData")->find("profession")->text() == "minecraft:cleric" &&
                offer.find("Offers")->find("Recipes")->items().front().find("uses")->integer() == 2 &&
                cargo.find("Inventory")->items().front().find("count")->integer() == 4 &&
                brain.find("Brain")->find("memories")->find("minecraft:home") &&
                patient.find("ConversionTime")->integer() == -1, "selected read-only fields");
        const bool modern = h.bundle.protocol == 772;
        const auto seller = view::command_feedback::village_label(a.front(), modern);
        const auto infected = view::command_feedback::village_label(b.front(), modern);
        require(seller.find("translate")->text() == "entity.minecraft.villager.cleric" &&
                infected.find("translate")->text() == "entity.minecraft.zombie_villager" &&
                h.engine->dump() == state, "feedback follows the profession of the live form only");
    }
}

CIRCUIT_TEST("frozen trades publish the sold item and escrow once, before the surrounding tick resumes") {
    for (auto game : releases) {
        Host h(game, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        h.selected({});
        SpawnResident worker;
        worker.no_ai = true;
        worker.position = {.5,0.,2.5};
        worker.profile.data.job = Profession::farmer;
        worker.profile.offers.push_back({{items::emerald,2}, {}, {items::bread,3}, 0, 1, 4, 0, 0, .05f, true});
        h.tick({SetPlayerSlot{player,hotbar_first,{items::emerald,4}},worker});
        const auto births = h.selected({h.packet("add_entity")});
        require(births.size() == 1, "one farmer");
        const auto network_id = protocol::open_packet(births.front())->fields.varint().value();
        const auto before = h.engine->dump();
        const auto seller = before.overworld().entities.at(0).id;
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        const auto baseline = engine_under_test()(h.bundle, 7, options, &before);
        h.sessions.ticking({20,true,0}, view::Sessions::TickNotice::none, h.out);
        const auto publish = [&] { h.sessions.publish(*baseline, h.out); h.out.flush(); };
        const auto commit = [&](int stage) {
            h.sessions.process(h.network, h.out, *baseline);
            const auto orders = h.queue.drain();
            require(orders.size() == 1, "one customer action");
            const auto receipt = h.engine->apply_command_prefix(orders);
            require(receipt.events.front().kind == TraceKind::command_applied &&
                    receipt.trades.at(player).open() == (stage < 3), "accepted transaction");
            auto damaged = receipt;
            if (stage == 0) damaged.sellers.clear();
            if (stage == 1) damaged.trades.at(player).target = {seller.value+1};
            if (stage == 2) {
                require(!receipt.trade_births.empty() &&
                        receipt.sellers.at({DimensionId::overworld,seller}).resident().profile.offers.at(0).uses == 1,
                        "the accepted purchase produces a complete seller and experience image");
                damaged.trade_births.pop_back();
            }
            if (stage == 3) damaged.trades.clear();
            bool rejected{};
            try { h.sessions.commit_prefix(orders, damaged); } catch (const std::logic_error&) { rejected = true; }
            require(rejected, "reject incomplete snapshots before exposing any state");
            h.sessions.commit_prefix(orders, receipt);
            publish();
        };
        h.input(h.play("interact").varint(network_id).varint(0).varint(0).boolean(false).take());
        commit(0);
        const auto menus = h.selected({h.packet("open_screen"),h.packet("merchant_offers")});
        require(menus.size() == 2, "merchant available while paused");
        const auto window = protocol::open_packet(menus.front())->fields.varint().value();
        h.input(h.play("select_trade").varint(0).take());
        commit(1);
        require(!h.selected({h.packet("container_set_slot"),h.packet("container_set_content")}).empty(),
                "payment projection");
        h.input(h.play("container_click").varint(window).varint(0).i16(2).i8(0).varint(1).varint(0).u8(0).take());
        commit(2);
        const auto orb = h.packet(h.bundle.protocol == 772 ? "add_entity" : "add_experience_orb");
        require(!h.selected({orb}).empty(), "experience is visible immediately");
        h.input(h.play("container_close").varint(window).take());
        commit(3);
        h.selected({});
        publish();
        h.engine->advance({});
        h.sessions.publish(*h.engine,h.out);
        h.out.flush();
        require(h.selected({h.packet("open_screen"),h.packet("merchant_offers"),orb}).empty(),
                "a repeated frozen publication and the settled tick never reopen the menu or duplicate the reward");
        const auto inventory = h.engine->player(player).value();
        require(!inventory.merchant.read().open() &&
                std::ranges::count(inventory.slots,ItemStack{items::emerald,2}) == 1 &&
                std::ranges::count(inventory.slots,ItemStack{items::bread,3}) == 1,
                "excess payment returned and goods delivered exactly once");
    }
}
} // namespace
} // namespace circuit::test::avatar
