// SPDX-License-Identifier: AGPL-3.0-only
#include "scene_fixture.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <format>
#include <iostream>
#include <set>

// Villagers and the sites they claim, compared with recordings of the official
// servers of 2026-12-23 (villagers, poi and gifts; 1.21.4 and 1.21.8 agree in
// all of these). An answer that still differs here is listed as open, and the
// case fails once it agrees. CIRCUIT_BEHAVIOR_TABLE=1 prints every answer. The
// long waits are asked on one release unless CIRCUIT_BEHAVIOR=all.
namespace circuit::test::scene {
namespace {
bool patient(const char* release) {
    const char* all = std::getenv("CIRCUIT_BEHAVIOR");
    return std::string_view(release) == releases[1] || (all && std::string_view(all) == "all");
}

class Answers {
public:
    explicit Answers(std::set<std::string_view> open) : open_(std::move(open)) {}
    void add(std::string_view name, bool same, std::string_view seen) {
        if (std::getenv("CIRCUIT_BEHAVIOR_TABLE")) std::cout << (same ? "SAME " : "DIFF ") << name << ": " << seen << '\n';
        if (same == open_.contains(name)) wrong_ += std::format("\n{}: {}{}", name, seen, same ? "; not open any more" : "");
    }
    void finish() const {
        require(wrong_.empty(), wrong_);
    }
private:
    std::set<std::string_view> open_;
    std::string wrong_;
};

// A hall of stone, 68 blocks long and 5 wide, with a glass ceiling.
struct Hall : Scene {
    static constexpr BlockPos corner{32, 64, 64};
    explicit Hall(const char* version, int daytime = 6000, std::uint8_t mode = 3) : Scene(version, mode) {
        tick({SetDayTime{daytime}, SetGameRule{"mobGriefing", 0}, ticket(100, {3, 4}, 3), ticket(101, {6, 4}, 3)});
        for (int i = 0; i < 3; ++i) tick();
        fill("-1 -1 -1 68 3 5 stone");
        fill("0 0 0 67 2 4 air");
        fill("-1 3 -1 68 3 5 glass");
    }
    static std::string at(double x, double y, double z) { return std::format("{} {} {}", corner.x + x, corner.y + y, corner.z + z); }
    // A large box takes more than one command.
    void edit(std::vector<CommandBody>& list, std::string_view text) const {
        CommandQueue placed;
        require(server::enqueue_placement(server::command_words(text), {}, bundle, placed) && placed.size(), text);
        for (auto& c : placed.drain()) list.push_back(std::move(c.body));
    }
    void fill(std::string_view text) {
        int a[6]{}, used{};
        require(std::sscanf(std::string(text).c_str(), "%d %d %d %d %d %d %n", a, a + 1, a + 2, a + 3, a + 4, a + 5, &used) == 6, text);
        std::vector<CommandBody> parts;
        edit(parts, std::format("fill {} {} {} {} {} {} {}", a[0] + corner.x, a[1] + corner.y, a[2] + corner.z, a[3] + corner.x,
                               a[4] + corner.y, a[5] + corner.z, text.substr(static_cast<std::size_t>(used))));
        tick(std::move(parts));
    }
    [[nodiscard]] CommandBody put(int x, int z, std::string_view what) const {
        return cell({corner.x + x, corner.y, corner.z + z}, what);
    }
    // The head is at x.
    [[nodiscard]] std::vector<CommandBody> bed(int x, int z = 2) const {
        return {put(x, z, "red_bed[part=head,facing=east]"), put(x - 1, z, "red_bed[part=foot,facing=east]")};
    }
    EntityId summon(std::string_view kind, double x, double z, std::string_view data = {}) {
        const auto ids = [&] {
            std::set<EntityId> found;
            (void)engine->visit_loaded_entities(level, [&](const Entity& e) { found.insert(e.id); });
            return found;
        };
        const auto before = ids();
        run(std::format("summon {} {} {{PersistenceRequired:1b{}{}}}", kind, at(x, 0, z), data.empty() ? "" : ",", data));
        for (const auto id : ids()) if (!before.contains(id)) return id;
        require(false, kind);
        return {};
    }
    EntityId villager(double x, std::string_view data = {}, double z = 2.5) { return summon("villager", x, z, data); }
    [[nodiscard]] Entity body(EntityId id) const {
        auto e = engine->entity(level, id);
        require(e.has_value(), "the body is there");
        return std::move(*e);
    }
    [[nodiscard]] VillageState mind(EntityId id) const { return body(id).resident(); }
    [[nodiscard]] double x(EntityId id) const { return body(id).position.x - corner.x; }
    // The number of ticks until something holds, or -1.
    template <class Test> int until(int limit, Test test) {
        for (int n = 1; n <= limit; ++n) {
            tick();
            if (test()) return n;
        }
        return -1;
    }
    void wait(int ticks) { for (int i = 0; i < ticks; ++i) tick(); }
};
constexpr std::string_view farmer = "VillagerData:{profession:\"minecraft:farmer\",level:2,type:\"minecraft:plains\"},Xp:10",
                           novice = "VillagerData:{profession:\"minecraft:farmer\",level:1,type:\"minecraft:plains\"}",
                           nitwit = "VillagerData:{profession:\"minecraft:nitwit\",level:1,type:\"minecraft:plains\"}";
std::string memory(std::string_view name, int x, int z = 2) {
    return std::format("{}:{{value:{{pos:[I;{},{},{}],dimension:\"minecraft:overworld\"}}}}", name, Hall::corner.x + x, Hall::corner.y, Hall::corner.z + z);
}
bool found(const std::optional<VillageSite>& site, int x) { return site && site->position.x == Hall::corner.x + x; }
bool any_job(const VillageState& v) { return v.potential_job || v.work; }

CIRCUIT_TEST("villagers claim sites as on both official servers") {
    for (const auto* release : releases) {
        Answers a({"6 closed sites delay the free one"});
        {
            Hall h(release);
            const auto id = h.villager(20.5);
            h.wait(60);
            h.tick({h.put(32, 2, "composter")});
            const int claim = h.until(100, [&] { return any_job(h.mind(id)); });
            a.add("a job site is claimed within 40 ticks", claim > 0 && claim <= 40, std::format("after {}", claim));
            const auto early = h.mind(id);
            a.add("the claim comes before the profession", early.potential_job && !early.work && !early.profile.data.worker(), "");
            const int job = h.until(400, [&] { return h.mind(id).work.has_value(); });
            a.add("the profession comes 47 to 95 ticks after a claim from 12 blocks", job >= 40 && job <= 105, std::format("after {}", job));
        }
        for (const bool bell : {false, true}) {
            Hall h(release);
            const auto id = h.villager(20.5);
            h.wait(60);
            h.tick(bell ? std::vector{h.put(32, 2, "bell")} : h.bed(32));
            const int claim = h.until(100, [&] { const auto v = h.mind(id); return bell ? v.meeting.has_value() : v.home.has_value(); });
            a.add(bell ? "a bell is claimed within 40 ticks" : "a bed is claimed within 40 ticks", claim > 0 && claim <= 40, std::format("after {}", claim));
        }
        for (const int far : {47, 60}) {
            Hall h(release);
            h.tick({h.put(5 + far, 2, "composter")});
            const auto id = h.villager(5.5);
            const int claim = h.until(60, [&] { return any_job(h.mind(id)); });
            a.add(std::format("a site {} blocks away is {}", far, far < 48 ? "found" : "too far"), (claim > 0) == (far < 48), std::format("after {}", claim));
        }
        {
            Hall h(release);
            h.tick({h.put(15, 2, "composter"), h.put(34, 2, "loom")});
            const auto id = h.villager(20.5);
            h.until(60, [&] { return any_job(h.mind(id)); });
            const auto v = h.mind(id);
            a.add("the nearer of two sites is taken", found(v.potential_job, 15) || found(v.work, 15), "");
        }
        {
            Hall h(release);
            h.tick({h.put(18, 2, "loom"), h.put(30, 2, "composter")});
            const auto id = h.villager(20.5, farmer);
            h.until(60, [&] { return any_job(h.mind(id)); });
            const auto v = h.mind(id);
            a.add("a farmer passes a loom by", found(v.potential_job, 30) || found(v.work, 30), "");
        }
        for (const auto data : {nitwit, std::string_view("Age:-100000")}) {
            Hall h(release);
            auto build = h.bed(24);
            build.push_back(h.put(18, 2, "composter"));
            h.tick(std::move(build));
            const auto id = h.villager(20.5, data);
            h.wait(200);
            const auto v = h.mind(id);
            a.add(data == nitwit ? "a nitwit claims a bed and no site" : "a child claims a bed and no site", v.home && !any_job(v),
                  std::format("bed {} site {}", v.home.has_value(), any_job(v)));
        }
        for (const int walled : {4, 6}) {
            Hall h(release);
            std::vector<CommandBody> build;
            h.edit(build, std::format("fill {} {} stone", Hall::at(20, 0, 0), Hall::at(21 + 2 * walled, 1, 1)));
            for (int i = 0; i < walled; ++i) build.push_back(h.put(21 + 2 * i, 0, "loom"));
            build.push_back(h.put(5, 2, "composter"));
            const auto id = h.villager(20.5);
            h.wait(60);
            const double x = h.x(id);
            h.tick(std::move(build));
            const int claim = h.until(200, [&] { return any_job(h.mind(id)); });
            // Four that cannot be reached cost nothing, a fifth takes the round.
            a.add(std::format("{} closed sites {} the free one", walled, walled == 4 ? "do not delay" : "delay"),
                  walled == 4 ? claim > 0 && claim <= 40 : claim > 25 && claim <= 80, std::format("after {} from {:.1f}", claim, x));
        }
        {
            Hall h(release);
            h.tick({h.put(20, 2, "composter")});
            const auto one = h.villager(18.5), two = h.villager(24.5);
            h.wait(300);
            a.add("one site employs one of two", h.mind(one).work.has_value() != h.mind(two).work.has_value(), "");
        }
        {
            Hall h(release);
            h.tick({h.put(20, 2, "bell")});
            std::vector<EntityId> all;
            for (int i = 0; i < 36; ++i) all.push_back(h.villager(10.5 + i % 30));
            h.wait(300);
            const auto held = std::ranges::count_if(all, [&](EntityId id) { return h.mind(id).meeting.has_value(); });
            a.add("a bell serves 32 of 36", held == 32, std::format("{}", held));
        }
        a.finish();
    }
}

CIRCUIT_TEST("villagers lose sites as on both official servers") {
    for (const auto* release : releases) {
        Answers a({"by day a broken bed stays in mind for 600 ticks",
                   "by day a broken bell stays in mind for 600 ticks",
                   "at night a broken bell stays in mind",
                   "a site replaced within a tick can be claimed again"});
        const auto settled = [&](Hall& h, std::string_view data) {
            auto build = h.bed(24);
            build.push_back(h.put(18, 2, "composter"));
            build.push_back(h.put(28, 2, "bell"));
            h.tick(std::move(build));
            return h.villager(20.5, std::format("{}{}Brain:{{memories:{{{},{},{}}}}}", data, data.empty() ? "" : ",", memory("home", 24),
                                                memory("job_site", 18), memory("meeting_point", 28)));
        };
        for (const int xp : {0, 1}) {
            Hall h(release);
            const auto id = settled(h, std::format("{},Xp:{}", novice, xp));
            h.wait(20);
            h.tick({h.put(18, 2, "air")});
            h.wait(4);
            const auto v = h.mind(id);
            a.add(std::format("a broken site is forgotten within 4 ticks with {} experience", xp), !v.work, "");
            a.add(xp ? "experience keeps the profession" : "without experience the profession goes too", v.profile.data.worker() == bool(xp), "");
        }
        for (const bool night : {false, true}) {
            Hall h(release, night ? 13000 : 6000);
            const auto id = settled(h, novice);
            h.wait(10);
            h.fill("22 0 2 29 0 2 air");
            h.wait(3);
            const auto soon = h.mind(id);
            h.wait(night ? 100 : 600);
            const auto late = h.mind(id);
            if (night) a.add("at night a broken bed is forgotten at once", !soon.home, "");
            else a.add("by day a broken bed stays in mind for 600 ticks", late.home.has_value(), "");
            a.add(night ? "at night a broken bell stays in mind" : "by day a broken bell stays in mind for 600 ticks", late.meeting.has_value(), "");
        }
        {
            Hall h(release);
            const auto id = settled(h, novice);
            h.wait(20);
            h.tick({h.put(18, 2, "air"), h.put(18, 2, "composter")});
            const auto other = h.villager(16.5);
            const int claim = h.until(200, [&] { return any_job(h.mind(other)); });
            a.add("a site replaced within a tick keeps its worker", found(h.mind(id).work, 18), "");
            a.add("a site replaced within a tick can be claimed again", claim > 0, std::format("after {}", claim));
        }
        {
            Hall h(release);
            const auto id = settled(h, novice);
            h.wait(20);
            h.tick({RemoveEntity{id}});
            const auto next = h.villager(20.5);
            const int claim = h.until(60, [&] { const auto v = h.mind(next); return any_job(v) && v.home && v.meeting; });
            a.add("the sites of a dead villager are free", claim > 0, std::format("after {}", claim));
        }
        a.finish();
    }
}

CIRCUIT_TEST("villagers keep the hours of both official servers") {
    for (const auto* release : releases) {
        Answers a({"a ringing bell sends them home"});
        const auto settled = [&](Hall& h, std::string_view data) {
            auto build = h.bed(26);
            build.push_back(h.put(16, 2, "composter"));
            build.push_back(h.put(36, 2, "bell"));
            h.tick(std::move(build));
            return h.villager(20.5, std::format("{},Brain:{{memories:{{{},{},{}}}}}", data, memory("home", 26), memory("job_site", 16), memory("meeting_point", 36)));
        };
        {
            Hall h(release, 1900);
            h.run("gamerule doDaylightCycle true");
            const auto id = settled(h, farmer);
            const int work = h.until(700, [&] { return std::abs(h.x(id) - 16.5) < 2.; });
            const auto then = h.engine->globals().day_time;
            a.add("work begins about 2000", work > 0 && then >= 1990 && then <= 2400, std::format("at {}", then));
            h.tick({SetDayTime{8900}});
            const int meet = h.until(900, [&] { return std::abs(h.x(id) - 36.5) < 5.; });
            const auto met = h.engine->globals().day_time;
            a.add("the bell gathers them about 9000", meet > 0 && met >= 9000 && met <= 9700, std::format("at {}", met));
            h.tick({SetDayTime{11900}});
            h.until(900, [&] { return h.mind(id).sleeping; });
            const auto bed = h.engine->globals().day_time;
            a.add("an adult is in bed between 12000 and 12320", h.mind(id).sleeping && bed > 12000 && bed <= 12320, std::format("at {}", bed));
            h.tick({SetDayTime{23950}});
            const int up = h.until(200, [&] { return !h.mind(id).sleeping; }) - 50;
            a.add("an adult is up 13 to 40 ticks after dawn", up >= 5 && up <= 45, std::format("after {}", up));
        }
        {
            Hall h(release, 13000);
            const auto id = h.villager(20.5, nitwit);
            h.wait(300);
            a.add("a nitwit without a bed does not sleep", !h.mind(id).sleeping, "");
        }
        {
            Hall h(release, 6000);
            const auto id = settled(h, farmer);
            h.wait(60);
            h.tick({h.put(38, 2, "redstone_block"), h.put(37, 2, "redstone_wire")});
            const int home = h.until(260, [&] { return std::abs(h.x(id) - 26.5) < 2.; });
            a.add("a ringing bell sends them home", home > 0, std::format("after {}", home));
        }
        a.finish();
    }
}

CIRCUIT_TEST("villagers restock as on both official servers") {
    for (const auto* release : releases) {
        Answers a({});
        for (const int uses : {16, 3, 1, 0}) {
            if (uses != 1 && !patient(release)) continue;
            Hall h(release, 2000);
            h.tick({h.put(20, 2, "composter")});
            const auto id = h.villager(21.5, std::format("{},Offers:{{Recipes:[{{buy:{{id:\"minecraft:wheat\",count:20}},sell:{{id:\"minecraft:emerald\",count:1}},"
                "uses:{},maxUses:16,xp:2,priceMultiplier:0.05f}}]}},Brain:{{memories:{{{}}}}}", farmer, uses, memory("job_site", 20)));
            const int when = h.until(1500, [&] { return h.mind(id).restocks > 0; });
            const auto v = h.mind(id);
            const auto& offer = v.profile.offers.at(0);
            if (!uses) { a.add("unused offers bring no visit of the day", when < 0 && !offer.demand, std::format("after {}, demand {}", when, offer.demand)); continue; }
            a.add(std::format("{} uses of 16 are refilled at work", uses), when > 0 && !offer.uses && offer.demand == 2 * uses - 16,
                  std::format("after {}, uses {}, demand {}", when, offer.uses, offer.demand));
            if (uses != 16) continue;
            const auto exhaust = [&] {
                h.rewrite([&](WorldDump& s) {
                    for (auto& e : s.level(level).entities) if (e.id == id) e.edit_resident().profile.offers.at(0).uses = 16;
                });
            };
            exhaust();
            const int again = h.until(3600, [&] { return h.mind(id).restocks > 1; });
            a.add("the second refill comes 2400 to 2820 ticks later", again >= 2390 && again <= 2830, std::format("after {}", again));
            exhaust();
            a.add("there is no third refill", h.until(3000, [&] { return h.mind(id).profile.offers.at(0).uses == 0; }) < 0, "");
        }
        a.finish();
    }
}

CIRCUIT_TEST("villagers gossip as on both official servers") {
    for (const auto* release : releases) {
        Answers a({"the first talk comes after 1200 ticks or later"});
        const auto value = [](const VillageState& v, GossipType type) {
            for (const auto& g : v.gossips) if (g.type == type) return g.value;
            return 0;
        };
        const auto story = [](std::string_view type, int n) { return std::format("{{Type:\"{}\",Target:[I;0,1,0,9],Value:{}}}", type, n); };
        if (patient(release)) {
            Hall h(release, 9500);
            h.fill("30 0 0 30 2 4 stone");
            h.fill("36 0 0 36 2 4 stone");
            const auto teller = h.villager(32.5, std::format("Gossips:[{},{},{},{},{}]", story("major_negative", 90), story("minor_negative", 180),
                story("minor_positive", 25), story("major_positive", 20), story("trading", 25)));
            const auto listener = h.villager(34.5);
            const int first = h.until(12000, [&] { return !h.mind(listener).gossips.empty(); });
            a.add("the first talk comes after 1200 ticks or later", first >= 1190, std::format("after {}", first));
            h.until(9000, [&] {
                const auto now = h.mind(listener);
                return value(now, GossipType::major_negative) && value(now, GossipType::minor_negative);
            });
            const auto v = h.mind(listener), t = h.mind(teller);
            a.add("major negative gossip loses 10", value(v, GossipType::major_negative) == 80, std::format("{}", value(v, GossipType::major_negative)));
            a.add("minor negative gossip loses 20", value(v, GossipType::minor_negative) == 160, std::format("{}", value(v, GossipType::minor_negative)));
            a.add("major positive gossip is not passed on", !value(v, GossipType::major_positive), "");
            a.add("the teller keeps the story", value(t, GossipType::major_negative) == 90, std::format("{}", value(t, GossipType::major_negative)));
        }
        {
            Hall h(release);
            const auto id = h.villager(20.5, std::format("Gossips:[{},{},{},{},{}]", story("major_negative", 90), story("minor_negative", 21),
                story("minor_positive", 25), story("major_positive", 20), story("trading", 25)));
            h.tick();
            h.rewrite([&](WorldDump& s) {
                for (auto& e : s.level(level).entities) if (e.id == id) e.edit_resident().decay -= 23990;
            });
            h.wait(20);
            const auto v = h.mind(id);
            a.add("a day wears gossip down", value(v, GossipType::major_negative) == 80 && !value(v, GossipType::minor_negative) &&
                  value(v, GossipType::minor_positive) == 24 && value(v, GossipType::major_positive) == 20 && value(v, GossipType::trading) == 23, "");
        }
        a.finish();
    }
}

CIRCUIT_TEST("villagers breed, flee and call golems as on both official servers") {
    for (const auto* release : releases) {
        Answers a({"5 calm villagers call a golem",
                   "a hero is given something within 6600 ticks",
                   "they flee vindicator from 10 blocks",
                   "they flee zoglin from 10 blocks",
                   "they flee illusioner from 12 blocks"});
        struct Pair { std::string_view name; int food, beds; bool child; };
        for (const auto& c : {Pair{"12 food each and a third bed bring a child", 12, 3, true}, Pair{"11 food are too little", 11, 3, false},
                              Pair{"there is no child without a third bed", 12, 2, false}}) {
            Hall h(release);
            h.fill("14 0 0 14 2 4 stone");
            h.fill("27 0 0 27 2 4 stone");
            for (int i = 0; i < c.beds; ++i) h.tick(h.bed(25, 2 * i));
            const auto one = h.villager(17.5, std::format("FoodLevel:{}", c.food)), two = h.villager(19.5, std::format("FoodLevel:{}", c.food));
            const int born = h.until(900, [&] { return h.bodies(EntityKind::villager).size() > 2; });
            const auto v = h.mind(one), w = h.mind(two);
            a.add(c.name, c.child ? born >= 270 && born <= 520 && v.age > 5900 && w.age > 5900 : born < 0,
                  std::format("after {}, ages {} {}, food {} {}", born, v.age, w.age, v.food, w.food));
        }
        struct Threat { std::string_view kind; int range; };
        for (const auto& t : {Threat{"zombie", 8}, Threat{"husk", 8}, Threat{"drowned", 8}, Threat{"zombie_villager", 8}, Threat{"vex", 8},
                              Threat{"vindicator", 10}, Threat{"zoglin", 10}, Threat{"evoker", 12}, Threat{"illusioner", 12}, Threat{"ravager", 12},
                              Threat{"pillager", 15}, Threat{"witch", 0}, Threat{"zombified_piglin", 0}, Threat{"skeleton", 0}, Threat{"creeper", 0}}) {
            std::string seen;
            bool same = true;
            for (const bool near : {true, false}) {
                if (!t.range && !near) continue;
                Hall h(release, 18000);
                const double range = !t.range ? 5 : near ? t.range - .7 : t.range + 1.7;
                (void)h.summon(t.kind, 20.5 + range, 2.5, "NoAI:1b");
                const auto id = h.villager(20.5);
                const int flees = h.until(near ? 45 : 25, [&] { return h.mind(id).panic > 0; });
                same &= (flees > 0) == (near && t.range > 0);
                seen += std::format("{} {:.1f} after {}", seen.empty() ? "" : ",", range, flees);
            }
            a.add(t.range ? std::format("they flee {} from {} blocks", t.kind, t.range) : std::format("they do not flee {}", t.kind), same, seen);
        }
        for (const int count : {4, 5}) {
            if (!patient(release)) continue;
            Hall h(release, 11000);
            h.fill("14 0 0 14 2 4 stone");
            h.fill("27 0 0 27 2 4 stone");
            for (int i = 0; i < count; ++i) (void)h.villager(17.5 + i, "Brain:{memories:{last_slept:{value:1L}}}");
            const int made = h.until(2600, [&] { return !h.bodies(EntityKind::iron_golem).empty(); });
            a.add(std::format("{} calm villagers {}", count, count == 5 ? "call a golem" : "call none"), (made > 0) == (count == 5), std::format("after {}", made));
        }
        if (patient(release)) {
            Hall h(release, 6000, 0);
            h.stand({Hall::corner.x + 20.5, double(Hall::corner.y), Hall::corner.z + 2.5});
            h.fill("19 0 0 19 2 4 stone");
            h.fill("23 0 0 23 2 4 stone");
            h.run("effect give @s hero_of_the_village infinite 0");
            (void)h.villager(22.5);
            const int gift = h.until(7000, [&] { return !h.bodies(EntityKind::item).empty(); });
            a.add("a hero is given something within 6600 ticks", gift >= 600 && gift <= 6700, std::format("after {}", gift));
        }
        a.finish();
    }
}
} // namespace
} // namespace circuit::test::scene
