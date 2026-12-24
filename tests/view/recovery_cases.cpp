// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/view/recovery.hpp"
#include "scene_fixture.hpp"
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <regex>
#include <set>

// A server keeps running when the records of a turn do not fit the
// presentation. The cases change the records that the sessions read. The
// world itself always runs as recorded.
namespace circuit::test::scene {
namespace {
struct Tampered final : view::recovery::Reads {
    explicit Tampered(const runtime::Engine& engine) : Reads(engine), records(engine.events()) {}
    const std::vector<TraceRecord>& events() const override { return records; }
    std::optional<Entity> entity(DimensionId d, EntityId id) const override {
        if (failing) throw std::logic_error("a failed read of the world");
        auto body = Reads::entity(d, id);
        if (body && change) change(*body);
        return body;
    }
    std::vector<TraceRecord> records;
    std::function<void(Entity&)> change;
    bool failing{};
};

// What the client knows from its packets.
struct Mirror {
    explicit Mirror(Scene& scene) : h(scene) {}
    void read() {
        const auto add = h.packet("add_entity"), remove = h.packet("remove_entities"), bundle = h.packet("bundle_delimiter");
        std::vector<int> wanted{add, remove, bundle};
        // The older release announces orbs without their identity.
        const bool nameless = h.bundle.protocol == 769;
        if (nameless) wanted.push_back(h.packet("add_experience_orb"));
        for (const auto& frame : h.selected(h.id, cursor, wanted)) {
            auto opened = protocol::open_packet(frame).value();
            auto& r = opened.fields;
            if (opened.id == bundle) open = !open;
            else if (opened.id == add) {
                const auto number = r.varint().value();
                const auto high = static_cast<std::uint64_t>(r.i64().value()), low = static_cast<std::uint64_t>(r.i64().value());
                bodies[number] = {high, low};
            } else if (opened.id != remove) bodies[r.varint().value()] = {};
            else for (auto n = r.varint().value(); n > 0; --n) bodies.erase(r.varint().value());
        }
    }
    // The client shows each body of the world once and waits for no bundle.
    void check(const std::string& what) {
        read();
        require(!open, what + ": an open bundle");
        std::multiset<std::pair<std::uint64_t, std::uint64_t>> shown, real;
        for (const auto& [_, id] : bodies) shown.insert(id);
        for (const auto& l : h.engine->dump().levels) for (const auto& e : l.entities) {
            if (h.bundle.protocol == 769 && e.kind == EntityKind::experience_orb) real.emplace();
            else real.emplace(e.uuid.high, e.uuid.low);
        }
        std::string missing;
        for (const auto& l : h.engine->dump().levels) for (const auto& e : l.entities)
            if (!shown.contains({e.uuid.high, e.uuid.low}))
                missing += std::format(" {} {} at {} {} {}", entity_kind_name(e.kind), e.id.value, e.position.x, e.position.y, e.position.z);
        for (const auto& [number, id] : bodies)
            if (!real.contains(id)) missing += std::format(" and with {} {:x}", number, id.first);
        require(shown == real, std::format("{}: {} bodies shown, {} in the world, without{}", what, shown.size(), real.size(), missing));
        require(!h.network.delivered(h.id).kicked, what + ": the player stays");
    }
    Scene& h;
    std::size_t cursor{};
    std::map<int, std::pair<std::uint64_t, std::uint64_t>> bodies;
    bool open{};
};

// One turn whose records are changed before the sessions read them.
template <class Edit> void turn(Scene& h, Edit edit, std::vector<CommandBody> extra = {}) {
    h.sessions.process(h.network, h.out, *h.engine);
    for (auto& body : extra) h.queue.admit(std::move(body)).value();
    h.sessions.prepare_tick(*h.engine);
    h.engine->advance(h.queue.drain());
    Tampered world(*h.engine);
    edit(world);
    h.sessions.publish(world, h.out);
    h.out.flush();
}
SetBlock pig_cage(const Scene& h, BlockPos at) {
    auto body = h.cell(at, "spawner");
    auto& set = contracts::get<SetBlock>(body);
    set.spawner.emplace(AnimalSpecies::pig);
    set.spawner->delay = 1;
    return set;
}
template <class F> std::string thrown(F f) {
    try {
        f();
    } catch (const std::exception& e) {
        return e.what();
    }
    return {};
}

CIRCUIT_TEST("a birth without a valid effect is dropped and shown from the current state") {
    for (auto version : releases) for (bool strict : {false, true}) {
        std::vector<std::string> reports;
        const auto sink = [&](std::string_view text) { reports.emplace_back(text); };
        Scene h(version, 1, strict ? std::function<void(std::string_view)>{} : sink);
        Mirror client(h);
        std::vector<CommandBody> field{SetGameRule{"doMobSpawning", 1}, SetDayTime{6000}, pig_cage(h, {5, 0, 5})};
        for (int x = 0; x <= 10; ++x) for (int z = 0; z <= 10; ++z) field.push_back(h.cell({x, -1, z}, "grass_block"));
        h.tick(std::move(field));
        int broken{};
        std::string error;
        for (int i = 0; i < 900 && broken < 2 && error.empty(); ++i)
            error = thrown([&] {
                turn(h, [&](Tampered& world) {
                    bool changed = false;
                    for (auto& e : world.records) if (e.kind == TraceKind::level_event && e.a == 2004) e.b = changed = true;
                    broken += changed;
                });
            });
        if (strict) {
            require(error == "invalid spawner effect", "a test fails hard: " + error);
            continue;
        }
        require(error.empty() && broken == 2 && !h.bodies(EntityKind::pig).empty(), "the server runs on: " + error);
        require(reports.size() == 1 && reports.front().contains("invalid spawner effect") &&
                reports.front().contains("> t=") && reports.front().contains("entity_spawned"),
                "one report with the records of the root");
        for (int i = 0; i < 25; ++i) h.tick();
        client.check("after the dropped births");
    }
}

CIRCUIT_TEST("a failed read of the world stops a server that recovers from mismatches") {
    for (auto version : releases) {
        int reports{};
        Scene h(version, 1, [&](std::string_view) { ++reports; });
        h.run("summon cow 3 0 3");
        const auto error = thrown([&] {
            for (int i = 0; i < 40; ++i) turn(h, [](Tampered& world) { world.failing = true; });
        });
        require(error == "a failed read of the world" && !reports, "the error of the engine arrives unchanged: " + error);
    }
}

CIRCUIT_TEST("a body that no packet can carry is left out until it can be shown") {
    for (auto version : releases) {
        std::vector<std::string> reports;
        Scene h(version, 1, [&](std::string_view text) { reports.emplace_back(text); });
        Mirror client(h);
        const auto bad = [](Tampered& world) {
            world.change = [](Entity& e) { if (e.kind == EntityKind::cow) e.position.x = std::numeric_limits<double>::quiet_NaN(); };
        };
        h.run("summon cow 3 0 3");
        h.run("summon pig 5 0 5");
        for (int i = 0; i < 30; ++i) turn(h, bad);
        client.read();
        require(!client.open && client.bodies.size() <= 2, "no bundle stays open");
        for (int i = 0; i < 45; ++i) h.tick();
        client.check("after the body is valid again");
    }
}

CIRCUIT_TEST("changed and missing records never stop a recovering server nor leave a wrong view") {
    std::size_t reports{};
    for (auto version : releases) for (unsigned seed = 1; seed <= 4; ++seed) {
        std::string last;
        Scene h(version, 0, [&](std::string_view text) { ++reports; last = text; });
        Mirror client(h);
        std::mt19937 random(seed);
        const auto pick = [&](std::size_t n) { return static_cast<std::size_t>(random() % n); };
        h.tick({SetGameRule{"doMobSpawning", 1}, SetGameRule{"randomTickSpeed", 300}, SetGameRule{"mobGriefing", 0},
                SetGameRule{"keepInventory", 1}, SetGameRule{"doImmediateRespawn", 1}, SetDayTime{21000},
                pig_cage(h, {7, 0, 7}), h.cell({3, -1, 7}, "sand"), h.cell({3, 0, 7}, "turtle_egg[eggs=3,hatch=1]"),
                SetPlayerSlot{player, hotbar_first, {items::iron_sword, 1}}});
        h.run("effect give @s resistance 1000 4 true");
        constexpr const char* work[]{"summon zombie 4 0 4", "summon cow 3 0 2", "summon arrow 2 3 2", "summon tnt 6 0 3 {fuse:4}",
            "summon item 2 1 2 {Item:{id:\"minecraft:stone\",count:3}}", "summon sheep 5 0 2", "summon lightning_bolt 6 0 6",
            "summon chicken 2 0 4", "summon slime 6 0 1 {Size:1}", "give @s stone 3", "summon experience_orb 2 1 1 {Value:3}",
            "kill @e[type=sheep]", "summon splash_potion 3 3 3", "clear @s stone"};
        for (int i = 0; i < 160; ++i) {
            if (i % 4 == 0) h.command(work[pick(std::size(work))]);
            if (i % 3 == 0 && !client.bodies.empty()) {
                const auto target = std::next(client.bodies.begin(), static_cast<int>(pick(client.bodies.size())))->first;
                h.input(h.play("interact").varint(target).varint(1).boolean(false).take());
                h.input(h.play("swing").varint(0).take());
            }
            const auto what = std::format("seed {} turn {} on {}", seed, i, version);
            std::string edit;
            const auto error = thrown([&] {
                turn(h, [&](Tampered& world) {
                    if (world.records.empty()) return;
                    const auto at = pick(world.records.size());
                    auto& e = world.records[at];
                    edit = describe(e);
                    switch (pick(6)) {
                    case 0: world.records.erase(world.records.begin() + static_cast<std::ptrdiff_t>(at)); break;
                    case 1: e.a ^= std::uint64_t{1} << pick(64); break;
                    case 2: e.b ^= std::uint64_t{1} << pick(64); break;
                    case 3: e.c ^= std::uint64_t{1} << pick(64); break;
                    case 4: e.kind = world.records[pick(world.records.size())].kind; break;
                    default: e.pos.y += 5000; break;
                    }
                    if (at < world.records.size()) edit += " => " + describe(world.records[at]);
                });
            });
            require(error.empty(), what + ": " + error + " after " + edit);
            client.read();
            require(!client.open, what + ": an open bundle after " + edit + "\n" + last);
        }
        // A changed record that still fits is shown as it is and can hide or
        // keep a body. The next mismatch in the neighbourhood repairs that.
        turn(h, [&](Tampered& world) {
            TraceRecord e{};
            e.key = {world.time(), Phase::entities, UINT64_MAX, 0};
            e.kind = TraceKind::creaking_recoil;
            e.pos = {0, 0, 0};
            world.records.push_back(e);
        }, {SetGameRule{"doMobSpawning", 0}});
        for (int i = 0; i < 45; ++i) h.tick();
        client.check(std::format("seed {} on {}", seed, version));
    }
    require(reports > 20, "the changes cause mismatches");
}

CIRCUIT_TEST("a frozen world shows the state after a receipt that cannot be checked") {
    for (auto version : releases) for (bool strict : {false, true}) {
        int reports{};
        const auto sink = [&](std::string_view) { ++reports; };
        Scene h(version, 0, strict ? std::function<void(std::string_view)>{} : sink);
        Mirror client(h);
        h.tick({SetPlayerSlot{player, hotbar_first, {items::stone, 5}}});
        Frozen world(h);
        const auto drop = [&](bool broken) {
            h.input(h.play("player_action").varint(4).position({0, 0, 0}).u8(0).varint(0).take());
            h.sessions.process(h.network, h.out, *world.still);
            const auto commands = h.queue.drain();
            auto receipt = h.engine->apply_command_prefix(commands);
            if (broken) receipt.bundle_drops.clear(), receipt.frozen_drops.clear(), receipt.events.front().b ^= 1;
            h.sessions.commit_prefix(commands, receipt);
            h.sessions.publish(*world.still, h.out);
            h.out.flush();
        };
        const auto error = thrown([&] { drop(true); });
        if (strict) {
            require(!error.empty(), "a test fails hard");
            continue;
        }
        require(error.empty(), "the server runs on: " + error);
        const auto later = thrown([&] {
            drop(false);
            world.thaw();
            for (int i = 0; i < 45; ++i) h.tick();
        });
        require(later.empty() && reports >= 1, "the next group and the thaw: " + later);
        client.check("after the thaw");
    }
}

CIRCUIT_TEST("the reads of a recovering server cover the whole engine interface") {
    const auto text = [](std::string_view path) {
        std::ifstream file(std::string(CIRCUIT_SOURCE_DIR "/") + std::string(path));
        return std::string(std::istreambuf_iterator<char>(file), {});
    };
    const auto header = text("include/circuit/runtime/engine.hpp"), forwards = text("src/view/recovery.hpp");
    const std::regex method("virtual [^;{=]*?[ &*]([a-z_]+)\\(");
    std::set<std::string> names;
    for (std::sregex_iterator it(header.begin(), header.end(), method), end; it != end; ++it) names.insert((*it)[1]);
    require(names.size() > 35, "the methods of the engine");
    for (const auto& name : names)
        // Only the owner of the world applies commands.
        require(name == "apply_command_prefix" || std::regex_search(forwards, std::regex(" " + name + "\\([^;{]*override")), name);
}
} // namespace
} // namespace circuit::test::scene
