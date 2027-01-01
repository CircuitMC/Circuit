// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/entity_clock.hpp>
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include <cstdlib>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>
#include <cmath>
#include <format>

namespace circuit::test {
namespace {
constexpr auto level = DimensionId::overworld;
constexpr const char* versions[]{"java-1.21.4", "java-1.21.8"};

// Keep two uninterrupted histories and restart a third from the bytes
// written after every turn, including the turn before a decision.
struct Village {
    const VersionBundle& bundle;
    runtime::EngineOptions options;
    std::unique_ptr<runtime::Engine> strict, reference, resumed;
    Admissions admit;
    static constexpr auto seed = 41;

    explicit Village(const char* version) : bundle(**BundleRegistry::select_for_replay(version, portal_rules)) {
        WorldDump initial;
        initial.entity_namespace = entity::Uuid{161, 83};
        initial.next_entity_id = 1;
        initial.time = 300;
        options.overworld_floor_y = 63;
        open(initial);
        tick({ticket(11, {}, 0), SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0},
              SetGameRule{"doDaylightCycle", 0}, SetGameRule{"mobGriefing", 0}, SetDifficulty{2}, SetDayTime{6000}});
    }

    void open(const WorldDump& state) {
        strict = runtime::strict_engine_factory()(bundle, seed, options, &state);
        reference = oracle::oracle_engine_factory()(bundle, seed, options, &state);
        resumed = runtime::strict_engine_factory()(bundle, seed, options, &state);
    }
    auto bytes(const WorldDump& state) const {
        return storage::encode_checkpoint({std::string(bundle.id), std::string(portal_rules), seed, state, {}},
                                          {.compression_level = 0});
    }
    void tick(std::vector<CommandBody> input = {}) {
        const auto commands = admit(std::move(input));
        strict->advance(commands);
        const auto state = strict->dump();
        const auto saved = bytes(state);
        for (auto* engine : {reference.get(), resumed.get()}) {
            engine->advance(commands);
            const auto other = engine->dump();
            require(state == other && digest(state) == digest(other) && saved == bytes(other) &&
                    strict->trace() == engine->trace() && strict->events() == engine->events() &&
                    strict->changes() == engine->changes() && strict->persistence() == engine->persistence(),
                    std::format("{} {} at tick {}", bundle.id, engine == reference.get() ? "oracle" : "restart", state.time));
        }
        const auto back = storage::decode_checkpoint(saved, {.expected_entity_namespace = state.entity_namespace});
        require(back && back->state == state, back ? "checkpoint changed the village" : back.error());
        resumed = runtime::strict_engine_factory()(bundle, seed, options, &back->state);
        require(resumed->dump() == state, "the restored world includes the same creatures");
    }
    VillageState mind(unsigned id = 1) const { return strict->entity(level, {id}).value().resident(); }
    BlockState block(std::string_view name) const {
        const auto id = registry::find_block(bundle.schema.content_release, name).value();
        return BlockState::registered(registry::block(id).default_state);
    }
};

void bed(std::vector<CommandBody>& build, BlockPos head) {
    for (bool top : {true, false})
        build.push_back(place(top ? head : head.relative(Direction::west),
            registry_block("red_bed", {{"facing","east"}, {"occupied","false"}, {"part",top ? "head" : "foot"}})));
}

CIRCUIT_TEST("villagers resume the next workstation search after five unreachable jobs") {
    for (const auto* version : versions) {
        Village h(version);
        constexpr BlockPos desk{7,64,14};
        std::vector<CommandBody> build;
        for (int x = 1; x <= 13; ++x) for (int z = 0; z < 4; ++z) for (int y = 64; y <= 65; ++y)
            build.push_back(place({x,y,z}, y == 64 && z == 1 && x % 2 == 0 ? h.block("loom") : blocks::stone()));
        build.push_back(place(desk, blocks::composter()));
        build.push_back(SpawnResident{.position = {7.5,64.,5.5}});
        h.tick(std::move(build));
        h.tick();
        require(h.mind().skipped_jobs == 5 && !h.mind().potential_job, "the closed looms took the first round");
        for (int i = 0; i < 40 && !h.mind().potential_job; ++i) h.tick();
        require(h.mind().potential_job == VillageSite{level, desk} && !h.mind().skipped_jobs,
                "the next round reached the composter");
        for (int i = 0; i < 120 && !h.mind().work; ++i) h.tick();
        require(h.mind().work == VillageSite{level, desk} && h.mind().profile.data.job == Profession::farmer,
                "the claim became a profession");
    }
}

CIRCUIT_TEST("villagers resume a trip home and keep the worker separate from the replacement ticket") {
    for (const auto* version : versions) {
        Village h(version);
        constexpr BlockPos desk{3,64,8}, home{11,64,8}, bell{13,64,8};
        SpawnResident farmer{.position = {4.5,64.,8.5}};
        farmer.profile.data.job = Profession::farmer;
        farmer.history.home = VillageSite{level, home};
        farmer.history.meeting = VillageSite{level, bell};
        farmer.history.work = VillageSite{level, desk};
        std::vector<CommandBody> build{place(desk, blocks::composter()), place(bell, h.block("bell"))};
        bed(build, home);
        build.push_back(farmer);
        h.tick(std::move(build));
        h.tick({place(desk, blocks::air()), place(desk, blocks::composter()),
                place(bell.relative(Direction::east), blocks::redstone_block())});
        require(h.mind().returning_home && h.mind().released_work && h.mind().work == farmer.history.work,
                "the bell and the loss of the ticket both survive the turn");
        h.tick({SpawnResident{.position = {2.5,64.,8.5}}});
        for (int i = 0; i < 120 && (h.mind().returning_home || !h.mind(2).work); ++i) h.tick();
        require(!h.mind().returning_home && h.strict->entity(level, {1})->position.x > 9.5 &&
                h.mind().work == farmer.history.work && h.mind(2).work == farmer.history.work,
                "the first worker reached home and the second claimed the new composter");
        h.tick({SetDayTime{13000}});
        for (int i = 0; i < 20 && !h.mind().sleeping; ++i) h.tick();
        require(h.mind().sleeping && h.mind().last_slept, "asleep at the remembered bed");
        h.tick({SetDayTime{100}});
        require(!h.mind().sleeping && h.mind().last_woken, "awake after the night");
        h.tick({place(home, blocks::air()), place(bell, blocks::air())});
        h.tick();
        require(h.mind().home && h.mind().meeting, "both memories survive the morning");
        h.tick({SetDayTime{13000}});
        require(!h.mind().home && h.mind().meeting, "only the missing bed is forgotten at night");
    }
}
CIRCUIT_TEST("villagers resume gossip and call a single golem while calm") {
    for (const auto* version : versions) {
        Village h(version);
        std::vector<CommandBody> group{SetDayTime{11000}};
        for (int i = 0; i < 5; ++i) {
            SpawnResident speaker{.position = {5.5+i,64.,8.5}};
            speaker.history.last_slept = 1;
            if (!i) speaker.history.gossips.push_back({{1,9}, GossipType::major_negative, 90});
            group.push_back(speaker);
        }
        h.tick(std::move(group));
        auto before = h.strict->dump();
        before.time = 1400;
        for (auto& e : before.level(level).entities) e.tick_count = 1390;
        h.open(before);
        for (int i = 0; i < 15; ++i) h.tick();
        const auto after = h.strict->dump();
        require(h.mind(2).gossips == std::vector<VillageGossip>{{{1,9}, GossipType::major_negative, 80}},
                "the listener heard the story once");
        require(std::ranges::count(after.overworld().entities, EntityKind::iron_golem, &Entity::kind) == 1 &&
                h.mind().golem_delay && h.mind(5).golem_delay, "one protector and a shared wait");
    }
}

CIRCUIT_TEST("villagers keep the remaining golem memory when their column returns") {
    for (const auto* version : versions) {
        Village h(version);
        h.tick({SpawnResident{.position = {7.5,64.,8.5}}});
        auto state = h.strict->dump();
        auto& actor = state.level(level).entities.front();
        auto& v = actor.edit_resident();
        // As saved for f_villager1, including after the official upgrade.
        v.last_slept = 77;
        v.golem_delay = 55;
        v.gift_delay = 400;
        h.open(state);
        h.tick({RemoveTicket{11}});
        h.tick();
        h.tick({ticket(12, {}, 0)});
        h.tick();
        const auto back = h.strict->dump().overworld().entities.at(0);
        require(back.uuid == actor.uuid && back.id != actor.id && !back.tick_count &&
                back.resident().last_slept == 77 && back.resident().golem_delay == 55 &&
                !back.resident().gift_delay, "only the saved memories return with the villager");
        h.tick();
        require(h.strict->entity(level, back.id).value().resident().golem_delay == 54,
                "the first active turn uses one tick of the memory");
    }
}

CIRCUIT_TEST("villagers resume panic after the threat leaves") {
    for (const auto* version : versions) for (auto kind : {GroundSpecies::vindicator, GroundSpecies::zoglin, GroundSpecies::illusioner}) {
        Village h(version);
        const double distance = kind == GroundSpecies::illusioner ? 11.3 : 9.3;
        SpawnGroundMob danger{.species = kind, .position = {2.5+distance,64.,8.5}, .no_ai = true, .persistent = true};
        danger.equipment = EquipmentProfile::initial(kind);
        // The escape route crosses the west edge of the starting chunk.
        h.tick({ticket(12, {-1,0}, 0), SetDayTime{18000}, SpawnResident{.position = {2.5,64.,8.5}}, danger});
        for (int i = 0; i < 15 && !h.mind().panic; ++i) h.tick();
        require(h.mind().panic, "a visible threat started a flight");
        h.tick({RemoveEntity{{2}}});
        require(!h.strict->entity(level, {2}) && h.mind().panic, "the resident still remembers the danger");
        for (int i = 0; i < 25 && h.mind().panic; ++i) h.tick();
        require(!h.mind().panic, "the wait ended across restarts");
    }
}
constexpr PlayerKey customer{25, 12};

bool long_waits() {
    const auto* mode = std::getenv("CIRCUIT_BEHAVIOR");
    return mode && std::string_view(mode) == "all";
}

CIRCUIT_TEST("villagers resume with a golem about to forget an absent player") {
    for (const auto* version : versions) {
        Village h(version);
        h.tick({SpawnGroundMob{.species = GroundSpecies::iron_golem, .position = {7.5,64.,8.5}, .health = 100.f}});
        auto angry = h.strict->dump();
        auto& guard = angry.level(level).entities.front().mob();
        guard.angry_at = customer;
        guard.anger_time = 2;
        h.open(angry);
        h.tick();
        const auto last = h.strict->entity(level, {1});
        require(last->mob().anger_time == 1 && last->mob().angry_at == customer, "one turn of anger remains");
        h.tick();
        const auto calm = h.strict->entity(level, {1});
        require(!calm->mob().anger_time && calm->mob().angry_at == PlayerKey{}, "the golem forgot its target");
        h.tick();
    }
}


CIRCUIT_TEST("villagers resume a discounted sale, promotion and both restocks") {
    using Action = PlayerMerchant::Action;
    for (const auto* version : versions) {
        Village h(version);
        constexpr BlockPos desk{7,64,9};
        SpawnResident seller{.position = {7.5,64.,8.5}};
        seller.history.work = VillageSite{level, desk};
        seller.history.last_work = 60;
        seller.profile.data.job = Profession::farmer;
        seller.profile.offers.push_back({{items::wheat,20}, {}, {items::emerald,1}, 0,16,10,0,0,.05f,false});
        h.tick({place(desk, blocks::composter()), seller, PlayerPresence{customer,{7.5,64.,6.5}}, PlayerMode{customer,0}});
        h.tick({SetPlayerSlot{customer, hotbar_first, {items::wheat,14}},
                PlayerEffect{customer, effects::id("hero_of_the_village").value(), 0, -1}});
        h.tick({PlayerVisit{customer,{1},0}});
        h.tick({PlayerMerchant{customer,{1},Action::select}});
        const auto paid = h.strict->player(customer)->merchant.read();
        require(paid.hero == 1 && paid.payment[0] == ItemStack{items::wheat,14}, "the hero paid the quoted price");
        h.tick({PlayerMerchant{customer,{1},Action::click,0,0,1,2}});
        require(h.mind().promotion && h.mind().profile.offers[0].uses == 1 && h.mind().profile.data.xp == 10,
                "the transaction queued a promotion");
        h.tick({PlayerMerchant{customer,{1},Action::close}});
        for (int i = 0; i < 150 && (!h.mind().restocks || h.mind().promotion); ++i) h.tick();
        const auto first = h.mind();
        require(first.profile.data.level == 2 && first.profile.offers.size() > 1 && first.restocks == 1 &&
                !first.profile.offers[0].uses && first.profile.offers[0].demand == -14, "more offers and the first refill");
        auto later = h.strict->dump();
        if (!long_waits()) later.time = static_cast<Tick>(first.restock + 2398);
        later.level(level).entities.front().edit_resident().profile.offers.front().uses = 16;
        h.open(later);
        h.tick();
        require(h.mind().restocks == 1 && h.mind().profile.offers[0].uses == 16, "the second visit is still too early");
        for (int i = 0; i < 2830 && h.mind().restocks != 2; ++i) h.tick();
        require(h.mind().restocks == 2 && !h.mind().profile.offers[0].uses && h.mind().profile.offers[0].demand == 2,
                "the second refill used the saved demand");
        h.tick({place(desk, blocks::air())});
        require(!h.mind().work && h.mind().profile.data.job == Profession::farmer, "experience kept the profession");
    }
}

// One table for each name, giving a stack that tells them apart.
struct GiftTable : RewardTable {
    std::string name;
    std::uint8_t count;
    GiftTable(std::string of, std::uint8_t n) : name(std::move(of)), count(n) {}
    const std::string& sequence() const noexcept override { return name; }
    SequenceIdHash sequence_hash() const noexcept override { return {1, count}; }
    std::optional<std::vector<ItemStack>> roll(const GameData&, RewardRandom& random, const RewardContext&) const override {
        (void)random.next_int(3);
        return std::vector<ItemStack>{{items::wheat_seeds, count}};
    }
};

CIRCUIT_TEST("a villager that comes back with its column has forgotten the wait for a gift") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        Entity e{EntityKind::villager};
        e.edit_resident().gift_delay = 400;
        gameplay::restart_entity_clock(e, **BundleRegistry::select_for_replay(version, portal_rules));
        require(!e.resident().gift_delay, "the first wait begins again");
    }
}

CIRCUIT_TEST("a villager offers a gift to a creative hero and ignores a spectating hero") {
    // villages/hero_gifts, with only the last step of the first wait left.
    auto game = std::make_shared<GameData>();
    const std::string table = "minecraft:gameplay/hero_of_the_village/unemployed_gift";
    game->reward_tables.emplace(table, std::make_shared<const GiftTable>(table, 1));
    const auto hero = effects::id("hero_of_the_village").value();
    for (const auto* version : versions) for (std::uint8_t mode : {1, 3}) {
        Village h(version);
        std::vector<CommandBody> hall{SpawnResident{.position = {7.5,64.,8.5}}, PlayerPresence{customer,{5.5,64.,8.5}},
                                      PlayerMode{customer,mode}, PlayerEffect{customer, hero, 0, -1}};
        for (int y : {64,65}) for (int x = 4; x <= 8; ++x) for (int z = 5; z <= 11; ++z)
            if (x == 4 || x == 8 || z == 5 || z == 11) hall.push_back(place({x,y,z}, blocks::stone()));
        h.tick(std::move(hall));
        const auto player = h.strict->player(customer);
        require(player->avatar->game_mode == mode && living::amplifier(player->avatar->living, hero) == 0,
                "both players have Hero of the Village I");
        auto state = h.strict->dump();
        state.level(level).entities.front().edit_resident().gift_delay = 120;
        h.options.data = game;
        h.open(state);
        for (int i = 0; i < 40 && !h.strict->entity(level, {2}); ++i) h.tick();
        const auto gift = h.strict->entity(level, {2});
        if (mode == 3) {
            require(!gift && h.mind().gift_delay == 120, "a spectator does not advance the wait");
        } else {
            require(gift && gift->kind == EntityKind::item && gift->item().stack == ItemStack{items::wheat_seeds, 1} &&
                    gift->item_thrower() == h.strict->entity(level, {1})->uuid, "the villager threw seeds");
        }
    }
}

CIRCUIT_TEST("villagers give gifts to creative heroes and skip spectators and resting hours") {
    // villages/hero_gifts, with the wait shortened to the first possible throw.
    auto game = std::make_shared<GameData>();
    const std::string table = "minecraft:gameplay/hero_of_the_village/unemployed_gift";
    game->reward_tables.emplace(table, std::make_shared<const GiftTable>(table, 1));
    const auto hero = effects::id("hero_of_the_village").value();
    struct Scene { int time; std::uint8_t mode; bool gives; };
    for (const auto* version : versions)
        for (const auto scene : {Scene{6000,1,true}, Scene{6000,3,false}, Scene{0,0,false}, Scene{13000,0,false}}) {
            Village h(version);
            h.options.data = game;
            h.open(h.strict->dump());
            SpawnResident giver{.position = {7.5,64.,8.5}};
            giver.profile.data.level = 2;
            giver.profile.data.xp = 20;
            h.tick({SetDayTime{scene.time}, giver, PlayerPresence{customer,{5.5,64.,8.5},scene.mode == 3},
                    PlayerMode{customer,scene.mode}});
            h.tick({PlayerEffect{customer, hero, 0, -1}});
            auto ready = h.strict->dump();
            auto& actor = ready.level(level).entities.front();
            actor.edit_resident().gift_delay = VillageState::gift_attempt - 19;
            h.open(ready);
            h.tick();
            const auto after = h.strict->dump();
            const auto count = std::ranges::count_if(after.overworld().entities, [&](const Entity& e) {
                return e.kind == EntityKind::item && e.item_thrower() == actor.uuid;
            });
            require(count == (scene.gives ? 1 : 0), std::format("gift at {} in mode {}", scene.time, scene.mode));
        }
}

CIRCUIT_TEST("villagers resume the wait for a gift and throw it to the hero they see") {
    auto game = std::make_shared<GameData>();
    std::uint8_t made{};
    for (const auto* name : {"baby", "unemployed", "farmer"}) {
        const auto id = std::format("minecraft:gameplay/hero_of_the_village/{}_gift", name);
        game->reward_tables.emplace(id, std::make_shared<const GiftTable>(id, ++made));
    }
    struct Who { Profession job; std::int32_t age; int gives; double height; };
    const auto hero = effects::id("hero_of_the_village").value();
    for (const auto* version : versions)
        for (const auto& who : {Who{Profession::farmer, 0, 3, 1.32}, Who{Profession::nitwit, 0, 2, 1.32}, Who{Profession::farmer, -9000, 1, .51}}) {
            Village h(version);
            h.options.data = game;
            h.open(h.strict->dump());
            SpawnResident giver{.position = {7.5,64.,10.5}};
            giver.profile.data.job = who.job;
            giver.profile.data.xp = 5;
            giver.age = who.age;
            // A corridor of five cells: the hero stands at its north end, or
            // out of sight behind that end.
            constexpr Vec3 within{7.5,64.,6.5}, behind{7.5,64.,3.5};
            std::vector<CommandBody> corridor{giver, PlayerPresence{customer,within}, PlayerMode{customer,0}};
            for (int y : {64, 65}) for (int z = 5; z <= 11; ++z) for (int x = 6; x <= 8; ++x)
                if (x != 7 || z == 5 || z == 11) corridor.push_back(place({x,y,z}, blocks::stone()));
            h.tick(std::move(corridor));
            const auto rest = [&](int ticks) { for (int i = 0; i < ticks; ++i) h.tick(); };
            const auto shorten = [&](std::uint16_t delay) {
                auto state = h.strict->dump();
                for (auto& e : state.level(level).entities)
                    if (e.kind == EntityKind::villager) e.edit_resident().gift_delay = delay;
                h.open(state);
            };
            const auto gifts = [&] {
                std::vector<Entity> found;
                for (const auto& e : h.strict->dump().overworld().entities) if (e.kind == EntityKind::item) found.push_back(e);
                return found;
            };
            rest(25);
            require(!h.mind().gift_delay, "nobody is owed a gift");
            h.tick({PlayerEffect{customer, hero, 0, -1}});
            rest(20);
            require(h.mind().gift_delay == 700 || h.mind().gift_delay == 680, "a hero in sight starts the first wait");
            shorten(300);
            h.tick({PlayerEffect{customer, hero, 0, 0}});
            const auto left = h.mind().gift_delay;
            rest(45);
            require(left >= 280 && h.mind().gift_delay == left, "the wait stands still without a hero");
            shorten(60);
            h.tick({PlayerPresence{customer,behind}, PlayerEffect{customer, hero, 0, -1}});
            rest(65);
            require(h.mind().gift_delay >= 700 && gifts().empty(), "a try without the hero starts another wait");
            shorten(120);
            rest(45);
            require(h.mind().gift_delay == 120 && gifts().empty(), "the wait stands still behind a wall");
            h.tick({PlayerPresence{customer,within}});
            for (int i = 0; i < 45 && gifts().empty(); ++i) h.tick();
            const auto thrown = gifts();
            require(thrown.size() == 1, "one gift");
            const auto& gift = thrown.front();
            const auto giving = h.strict->entity(level, {1}).value();
            require(gift.item().stack == ItemStack{items::wheat_seeds, static_cast<std::uint8_t>(who.gives)}, "the table follows age and profession");
            require(gift.item_thrower() == giving.uuid && gift.item().pickup_delay >= 9, "the villager threw it");
            const Vec3 way{within.x - giving.position.x, 0, within.z - giving.position.z};
            const auto speed = std::hypot(gift.velocity.x, gift.velocity.z), far = std::hypot(way.x, way.z);
            require(std::abs(speed - .3) < .02 && (gift.velocity.x * way.x + gift.velocity.z * way.z) > .98 * speed * far &&
                    std::abs(gift.position.y - 64 - who.height) < .05, "towards the hero from below its eyes");
            require(h.mind().gift_delay >= 700 && h.mind().gift_delay <= VillageState::longest_gift_delay, "and waits again");
        }
}

CIRCUIT_TEST("villagers resume courtship and give the spare bed to the child") {
    for (const auto* version : versions) {
        Village h(version);
        std::vector<CommandBody> build;
        for (int z : {5,8,11}) bed(build, {11,64,z});
        SpawnResident first{.position = {6.5,64.,8.5}}, second{.position = {8.5,64.,8.5}};
        first.history.home = VillageSite{level,{11,64,5}};
        second.history.home = VillageSite{level,{11,64,11}};
        first.history.inventory = {{items::bread,3}};
        second.food = 12;
        build.push_back(first);
        build.push_back(second);
        h.tick(std::move(build));
        for (int i = 0; i < 50 && !h.mind().breeding; ++i) h.tick();
        require(h.mind().mate == EntityId{2} && h.mind(2).mate == EntityId{1}, "each parent remembers the other");
        for (int i = 0; i < 520 && !h.strict->entity(level, {3}); ++i) h.tick();
        require(h.mind(3).age < 0 && h.mind(3).home == VillageSite{level,{11,64,8}} &&
                h.mind().age > 5900 && h.mind(2).age > 5900 && h.mind().inventory.empty() && !h.mind(2).food,
                "a single birth paid for by both parents");
        h.tick();
    }
}

CIRCUIT_TEST("villagers resume infection, the golden apple and the cure") {
    for (const auto* version : versions) {
        Village h(version);
        SpawnResident patient{.position = {7.5,64.,8.5}, .health = 1.f, .no_ai = true, .persistent = true};
        patient.profile.data = {VillagerType::taiga, Profession::cleric, 2, 41};
        patient.profile.offers.push_back({{items::emerald,2}, {}, {items::bread,1}});
        patient.history.gossips.push_back({{1,9}, GossipType::trading, 4});
        patient.tags = {"t1","t2"};
        h.tick({SetDifficulty{3}, SetDayTime{18000}, patient, SpawnZombie{.position = {8.7,64.,8.5}, .persistent = true}});
        for (int i = 0; i < 20 && h.strict->entity(level, {1}); ++i) h.tick();
        const auto attacker = h.strict->entity(level, {2})->uuid;
        auto remembered = patient.history.gossips;
        remembered.push_back({{attacker.high, attacker.low}, GossipType::minor_negative, 25});
        const auto infected = h.strict->entity(level, {3}).value();
        require(infected.kind == EntityKind::zombie_villager && infected.resident().profile == patient.profile &&
                infected.resident().gossips == remembered, "the zombie kept the trades and remembers the attacker");
        h.tick({RemoveEntity{{2}}, PlayerPresence{customer,{7.5,64.,6.5}}, PlayerMode{customer,0},
                SetPlayerSlot{customer, hotbar_first, {items::golden_apple,1}}});
        auto weak = h.strict->dump();
        require(weak.level(level).entities.front().set_splash_effects({{effects::id("weakness").value(), {{0,200}}}}),
                "prepare Weakness");
        h.open(weak);
        h.tick({PlayerVisit{customer,infected.id,0}});
        require(h.mind(3).curing > 0 && h.mind(3).healer == customer && h.strict->player(customer)->slots[hotbar_first].empty(),
                "the apple started the cure");
        h.tick();
        if (!long_waits()) {
            auto ending = h.strict->dump();
            ending.level(level).entities.front().edit_resident().curing = 5;
            h.open(ending);
        }
        for (int i = 0; i < 6000 && h.strict->entity(level, {3}); ++i) h.tick();
        const auto healed = h.strict->entity(level, {4}).value();
        remembered.push_back({customer, GossipType::minor_positive, 25});
        remembered.push_back({customer, GossipType::major_positive, 20});
        require(healed.kind == EntityKind::villager && healed.resident().profile == patient.profile &&
                healed.resident().gossips == remembered && healed.mob().tags == EntityTags::make(patient.tags).value(),
                "the replacement kept the old memories and the healer's reputation");
        h.tick();
    }
}
} // namespace
} // namespace circuit::test
