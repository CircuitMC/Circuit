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
    std::optional<PlayerInventory> player(PlayerKey key) const override {
        auto image = Reads::player(key);
        if (image && carried) carried(*image);
        return image;
    }
    Result<std::optional<BlockEntity>> block_entity(DimensionId d, BlockPos p) const override {
        auto image = Reads::block_entity(d, p);
        if (image && *image && tile) tile(**image);
        return image;
    }
    std::optional<runtime::ColumnSnapshot> column(ChunkKey key) const override {
        auto image = Reads::column(key);
        if (image && tile) for (auto& [_, entity] : image->block_entities) tile(entity);
        if (image && cells) cells(*image);
        return image;
    }
    const MapData* map(std::int32_t id) const override {
        const auto* image = Reads::map(id);
        if (!image || !chart) return image;
        charted = *image;
        chart(charted);
        return &charted;
    }
    std::vector<TraceRecord> records;
    std::function<void(Entity&)> change;
    std::function<void(PlayerInventory&)> carried;
    std::function<void(BlockEntity&)> tile;
    std::function<void(runtime::ColumnSnapshot&)> cells;
    std::function<void(MapData&)> chart;
    mutable MapData charted;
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
                if (!a_target(h.bundle, r.varint().value())) things.insert(number);
            } else if (opened.id != remove) things.insert(bodies.insert_or_assign(r.varint().value(), std::pair<std::uint64_t, std::uint64_t>{}).first->first);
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
    std::set<int> things; // no client attacks these
    bool open{};
};

// One turn whose records are changed before the sessions read them.
template <class Edit> void turn(Host& h, Edit edit, std::vector<CommandBody> extra = {}) {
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
        for (int i = 0; i < 900 && broken < 2 && error.empty(); ++i) {
            h.answer();
            error = thrown([&] {
                turn(h, [&](Tampered& world) {
                    bool changed = false;
                    for (auto& e : world.records) if (e.kind == TraceKind::level_event && e.a == 2004) e.b = changed = true;
                    broken += changed;
                });
            });
        }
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
                if (!client.things.contains(target)) h.input(h.play("interact").varint(target).varint(1).boolean(false).take());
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

CIRCUIT_TEST("an End crystal still explodes after the records of another one were dropped") {
    for (auto version : releases) {
        std::vector<std::string> reports;
        Scene h(version, 0, [&](std::string_view text) { reports.emplace_back(text); });
        h.run("fill -4 -1 -4 4 -1 6 obsidian");
        h.run("gamemode creative @s");
        for (bool broken : {true, false}) {
            Mirror client(h);
            client.cursor = h.network.delivered(h.id).frames.size();
            h.command("summon minecraft:end_crystal 0.5 0 2.5");
            h.tick();
            client.read();
            require(client.bodies.size() == 1, "a visible crystal");
            const auto before = h.selected({h.packet("explode")}).size();
            h.input(h.play("interact").varint(client.bodies.begin()->first).varint(1).boolean(false).take());
            bool changed{};
            turn(h, [&](Tampered& world) {
                for (auto& e : world.records) if (e.kind == TraceKind::crystal_blast_source) {
                    changed = true;
                    if (broken) e.a ^= 1;
                }
            });
            require(changed, "the crystal explodes in the world");
            require(reports.size() == 1, std::format("{} reports on {}: {}", reports.size(), version, reports.back()));
            require(h.selected({h.packet("explode")}).size() == before + !broken, "a valid explosion is shown");
        }
    }
}

// Puts a record that cannot be shown before the first root with this record.
// Returns whether there is one.
bool spoil(Tampered& world, TraceKind kind) {
    auto& all = world.records;
    auto at = std::ranges::find(all, kind, &TraceRecord::kind);
    if (at == all.end()) return false;
    const auto root = [&](const TraceRecord& e) {
        return e.key.level == at->key.level && e.key.phase == at->key.phase && e.key.root == at->key.root;
    };
    auto bad = *at;
    auto first = at - all.begin();
    while (first && root(all[static_cast<std::size_t>(first) - 1])) --first;
    bad.kind = TraceKind::gateway_pulse;
    bad.a = 1;
    all.insert(all.begin() + first, bad);
    return true;
}

CIRCUIT_TEST("a dropped root still delivers the messages that no later state repeats") {
    for (auto version : releases) {
        std::vector<std::string> reports;
        Scene h(version, 0, [&](std::string_view text) { reports.emplace_back(text); });
        Mirror client(h);
        const auto fresh = [&](std::string_view name) { return h.selected({h.packet(name)}); };
        int sequence{};
        const auto use = [&](const char* packet, BlockPos at) {
            auto w = h.play(packet).varint(0);
            if (packet == std::string_view("use_item_on"))
                w.position({at.x, at.y, at.z}).varint(1).f32(.5f).f32(1).f32(.5f).boolean(false).boolean(false).varint(++sequence);
            else w.varint(++sequence).f32(0).f32(60);
            h.input(w.take());
        };
        const auto dropped = [&](TraceKind kind) {
            bool seen{};
            for (int i = 0; i < 40 && !seen; ++i) turn(h, [&](Tampered& world) { seen = spoil(world, kind); });
            require(seen, std::format("a record {} on {}", static_cast<int>(kind), version));
        };
        h.run("fill -3 -1 -3 6 -1 6 stone");

        // The reply of a command.
        h.drain();
        h.command("summon minecraft:pig 4.5 0 4.5");
        dropped(TraceKind::entity_spawned);
        require(fresh("system_chat").size() == 1, "the reply to a summon");

        // The window that the rules opened, and the lid that follows later.
        // Both are the same as without a mismatch.
        std::vector<std::string> lids;
        for (bool broken : {false, true}) {
            const BlockPos chest{broken ? 3 : 2, 0, 2};
            h.tick({h.cell(chest, "chest")});
            h.drain();
            use("use_item_on", chest);
            auto mark = h.read;
            if (broken) dropped(TraceKind::container_opened);
            else h.tick();
            const auto screens = h.selected(h.id, mark, {h.packet("open_screen")});
            require(screens.size() == 1, std::format("the window of the chest on {}", version));
            h.tick(), h.tick();
            h.input(h.play("container_close").varint(protocol::open_packet(screens.front())->fields.varint().value()).take());
            for (int i = 0; i < 12; ++i) h.tick();
            auto& seen = lids.emplace_back();
            for (const auto& bytes : fresh("block_event")) {
                auto opened = protocol::open_packet(bytes).value();
                (void)opened.fields.i64().value();
                const auto action = opened.fields.u8().value();
                seen += std::format(" {}/{}", action, opened.fields.u8().value());
            }
        }
        require(lids[0].starts_with(" 1/1") && lids[0].ends_with(" 1/0") && lids[1] == lids[0],
                std::format("the lid on {}:{} and{}", version, lids[0], lids[1]));

        // The place the player was moved to.
        h.tick({SetPlayerSlot{player, hotbar_first, {items::ender_pearl, 1}}});
        h.drain();
        use("use_item", {});
        dropped(TraceKind::pearl_arrival);
        const auto moves = fresh("player_position");
        require(moves.size() == 1, std::format("the arrival of a pearl on {}", version));
        h.confirm(protocol::open_packet(moves.front())->fields.varint().value());
        h.tick();
        for (int i = 0; i < 45; ++i) h.tick();
        h.drain();
        turn(h, [&](Tampered& world) {
            TraceRecord e{};
            e.key = {world.time(), Phase::block_entities, 7, 0};
            e.kind = TraceKind::gateway_pulse;
            e.a = 1;
            world.records.push_back(e);
            ++e.key.seq;
            e.kind = TraceKind::gateway_arrival;
            e.pos = {1, 0, 1};
            e.a = player.hi, e.b = player.lo;
            world.records.push_back(e);
        });
        require(fresh("player_position").size() == 1, std::format("the arrival at a gateway on {}", version));
    }
}

CIRCUIT_TEST("a trade that ends in a dropped root closes its window") {
    for (auto version : releases) {
        Scene h(version, 0, [](std::string_view) {});
        Mirror client(h);
        h.run("fill -3 -1 -3 6 -1 6 stone");
        h.run("summon minecraft:villager 1.5 0 1.5 {VillagerData:{profession:\"minecraft:farmer\",level:1,type:\"minecraft:plains\"},NoAI:1b}");
        h.tick();
        client.read();
        require(client.bodies.size() == 1, "a visible villager");
        h.drain();
        h.input(h.play("interact").varint(client.bodies.begin()->first).varint(0).varint(0).boolean(false).take());
        h.tick(), h.tick();
        require(h.selected({h.packet("open_screen")}).size() == 1, std::format("the trades on {}", version));
        // The rules can end it without the client.
        bool seen{};
        turn(h, [&](Tampered& world) { seen = spoil(world, TraceKind::merchant_closed); },
             {CloseContainer{player, {.5, 1, .5}, {}, false}});
        require(seen, "the rules end the trade");
        require(h.selected({h.packet("container_close")}).size() == 1, std::format("the window closes on {}", version));
    }
}

CIRCUIT_TEST("three colors of a sheep in one turn stay linked after the second one was dropped") {
    for (auto version : releases) {
        std::vector<std::string> reports;
        Scene h(version, 0, [&](std::string_view text) { reports.emplace_back(text); });
        Mirror client(h);
        h.tick({SpawnAnimal{AnimalSpecies::sheep, {1.5, 0, 1.5}}});
        h.tick({SetPlayerSlot{player, hotbar_first, {items::red_dye, 2}},
                SetPlayerSlot{player, offhand_slot, {items::blue_dye, 1}}});
        client.read();
        require(client.bodies.size() == 1, "a visible sheep");
        for (int hand : {0, 1, 0})
            h.input(h.play("interact").varint(client.bodies.begin()->first).varint(0).varint(hand).boolean(false).take());
        int dyes{};
        turn(h, [&](Tampered& world) {
            dyes = static_cast<int>(std::ranges::count(world.records, TraceKind::sheep_dyed, &TraceRecord::kind));
            const auto first = std::ranges::find(world.records, TraceKind::sheep_dyed, &TraceRecord::kind);
            const auto second = std::find_if(first == world.records.end() ? first : first + 1, world.records.end(),
                                             [](const auto& e) { return e.kind == TraceKind::sheep_dyed; });
            if (second == world.records.end()) return;
            auto bad = *second;
            bad.kind = TraceKind::gateway_pulse;
            bad.a = 1;
            world.records.insert(second, bad);
        });
        require(dyes == 3, std::format("{} dyes in one turn on {}", dyes, version));
        require(reports.size() == 1, std::format("only the dropped root is reported on {}: {}", version, reports.back()));
    }
}

CIRCUIT_TEST("a warden that left the world in its own phase does not stop the view") {
    for (auto version : releases) {
        Scene h(version);
        turn(h, [&](Tampered& world) {
            TraceRecord e{};
            e.key = {world.time(), Phase::entities, 999, 0};
            e.kind = TraceKind::warden_status;
            e.a = 999, e.b = 61;
            world.records.push_back(e);
            ++e.key.seq;
            e.kind = TraceKind::entity_removed;
            e.b = std::to_underlying(gameplay::RemovalReason::command);
            e.c = std::to_underlying(EntityKind::warden);
            world.records.push_back(e);
        });
        require(!h.network.delivered(h.id).kicked, "the player stays");
    }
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

CIRCUIT_TEST("a sign written in a frozen world is shown after its receipt was refused") {
    constexpr BlockPos base{0, 0, 2}, at{0, 1, 2};
    for (auto version : releases) {
        int reports{};
        Scene h(version, 0, [&](std::string_view) { ++reports; });
        h.tick({h.cell(base, "stone"), SetPlayerSlot{player, hotbar_first, {items::oak_sign, 1}}});
        h.input(h.play("use_item_on").varint(0).position({base.x, base.y, base.z}).varint(1)
                    .f32(.5f).f32(1).f32(.5f).boolean(false).boolean(false).varint(1).take());
        h.tick();
        const auto placed = h.engine->block_entity(level, at);
        require(placed && *placed && (*placed)->sign, "a sign");
        h.drain();
        Frozen world(h);
        h.input(h.play("sign_update").position({at.x, at.y, at.z}).boolean(true).string("spoken", 384)
                    .string("", 384).string("", 384).string("", 384).take());
        h.sessions.process(h.network, h.out, *world.still);
        const auto commands = h.queue.drain();
        auto receipt = h.engine->apply_command_prefix(commands);
        require(receipt.signs.size() == 1 && std::ranges::count(receipt.events, TraceKind::sign_text, &TraceRecord::kind) == 1,
                "the sign is written");
        ++receipt.first_root;
        h.sessions.commit_prefix(commands, receipt);
        h.sessions.publish(*world.still, h.out);
        h.out.flush();
        const auto tiles = h.selected({h.packet("block_entity_data")});
        const auto holds = [](const Bytes& frame, std::string_view text) {
            return !std::ranges::search(frame, text, {}, [](std::byte b) { return std::to_integer<char>(b); }).empty();
        };
        require(reports == 1 && tiles.size() == 1 && holds(tiles.front(), "spoken"),
                std::format("the text of the refused receipt: {} reports, {} tiles", reports, tiles.size()));
        world.thaw();
        for (int i = 0; i < 25; ++i) h.tick();
    }
}

// Leaves something out of a receipt or changes one of its records.
template <class Pick> std::string damage(runtime::CommandPrefix& receipt, Pick pick) {
    const std::vector<std::pair<const char*, std::function<void()>>> parts{
        {"target", [&] { ++receipt.target; }}, {"first root", [&] { ++receipt.first_root; }},
        {"all records", [&] { receipt.events.clear(); }}, {"drops", [&] { receipt.frozen_drops.clear(); }},
        {"players", [&] { receipt.frozen_players.clear(); }}, {"block drops", [&] { receipt.block_use_drops.clear(); }},
        {"carts", [&] { receipt.carts.clear(); }}, {"passengers", [&] { receipt.passengers.clear(); }},
        {"riders", [&] { receipt.riders.clear(); }}, {"spins", [&] { receipt.spin_vitals.clear(); }}};
    if (const auto choice = pick(3 * parts.size()); choice < parts.size()) {
        parts[choice].second();
        return parts[choice].first;
    }
    const auto at = pick(receipt.events.size());
    auto& e = receipt.events[at];
    auto text = describe(e);
    switch (pick(6)) {
    case 0: receipt.events.erase(receipt.events.begin() + static_cast<std::ptrdiff_t>(at)); return "without " + text;
    case 1: e.a ^= std::uint64_t{1} << pick(64); break;
    case 2: e.b ^= std::uint64_t{1} << pick(64); break;
    case 3: e.c ^= std::uint64_t{1} << pick(64); break;
    case 4: e.kind = receipt.events[pick(receipt.events.size())].kind; break;
    default: e.pos.y += 5000; break;
    }
    return text + " => " + describe(e);
}

CIRCUIT_TEST("damaged receipts of a frozen world never stop a recovering server nor leave a wrong view") {
    std::size_t reports{};
    for (auto version : releases) for (unsigned seed = 1; seed <= 6; ++seed) {
        std::string last;
        Scene h(version, 0, [&](std::string_view text) { ++reports; last = text; });
        Mirror client(h);
        std::mt19937 random(seed);
        const auto pick = [&](std::size_t n) { return static_cast<std::size_t>(random() % n); };
        h.run("fill -3 -1 -3 6 -1 6 stone");
        for (const auto* text : {"summon oak_boat 2.5 0 0.5", "summon minecart 0.5 0 2.5", "summon chest_minecart 2.5 0 2.5",
                                 "summon pig 3.5 0 1.5", "summon cow 1.5 0 3.5", "summon creeper 3.5 0 3.5 {NoAI:1b}",
                                 "effect give @s resistance 1000 4 true"}) h.run(text);
        h.tick({SetGameRule{"doImmediateRespawn", 1}, h.cell({2, 0, -2}, "chest"), h.cell({3, 0, -2}, "lever[face=floor]"),
                SpawnAnimal{AnimalSpecies::sheep, {-1.5, 0, 1.5}}, SetPlayerSlot{player, hotbar_first, {items::stone, 64}},
                SetPlayerSlot{player, hotbar_first + 1, {items::red_dye, 9}}, SetPlayerSlot{player, hotbar_first + 2, {items::wheat, 9}},
                SetPlayerSlot{player, hotbar_first + 3, {items::ender_pearl, 9}}, SetPlayerSlot{player, hotbar_first + 4, {items::bucket, 3}}});
        client.read();
        {
            Frozen world(h);
            int sequence = 0;
            for (int i = 0; i < 60; ++i) {
                h.input(h.play("set_carried_item").i16(static_cast<std::int16_t>(pick(5))).take());
                const auto body = client.bodies.empty() ? 0 : std::next(client.bodies.begin(), static_cast<int>(pick(client.bodies.size())))->first;
                switch (pick(6)) {
                case 0: h.input(h.play("player_action").varint(4).position({0, 0, 0}).u8(0).varint(++sequence).take()); break;
                case 1: if (!client.things.contains(body)) h.input(h.play("interact").varint(body).varint(1).boolean(false).take()); break;
                case 2: h.input(h.play("interact").varint(body).varint(0).varint(0).boolean(false).take()); break;
                case 3: h.input(h.play("use_item").varint(0).varint(++sequence).f32(0).f32(60).take()); break;
                case 4: h.input(h.play("player_command").varint(1).varint(0).varint(0).take()); break;
                default:
                    h.input(h.play("use_item_on").varint(0).position({static_cast<int>(pick(4)), pick(2) ? -1 : 0, static_cast<int>(pick(4)) - 2})
                                .varint(1).f32(.5f).f32(1).f32(.5f).boolean(false).boolean(false).varint(++sequence).take());
                }
                std::string edit = "nothing";
                const auto error = thrown([&] {
                    h.sessions.process(h.network, h.out, *world.still);
                    h.sessions.prepare_frozen_players(*world.still);
                    if (const auto commands = h.queue.drain(); !commands.empty()) {
                        auto receipt = h.engine->apply_command_prefix(commands);
                        if (pick(2)) edit = damage(receipt, pick);
                        h.sessions.commit_prefix(commands, receipt);
                    }
                    // Now and then the group is not shown before the next one.
                    if (pick(8)) h.sessions.publish(*world.still, h.out);
                    h.out.flush();
                });
                const auto what = std::format("seed {} turn {} on {} after {}", seed, i, version, edit);
                require(error.empty(), what + ": " + error);
                client.read();
                require(!client.open && !h.network.delivered(h.id).kicked, what + "\n" + last);
            }
            const auto error = thrown([&] {
                world.thaw();
                for (int i = 0; i < 45; ++i) h.tick();
            });
            require(error.empty(), std::format("the thaw of seed {} on {}: {}", seed, version, error));
        }
        client.check(std::format("seed {} on {}", seed, version));
    }
    require(reports > 20, "the changes cause mismatches");
}

CIRCUIT_TEST("an item that no packet can hold is shown without its data and sent once") {
    for (auto version : releases) for (bool unknown : {false, true}) for (bool strict : {true, false}) {
        std::vector<std::string> reports;
        const auto sink = [&](std::string_view text) { reports.emplace_back(text); };
        Scene h(version, 0, strict ? std::function<void(std::string_view)>{} : sink);
        const auto foreign = ComponentPatch::make(h.bundle.protocol == 769 ? 772 : 769, {{5, {std::byte{8}, std::byte{0}, std::byte{0}}}}, {}, {});
        const auto bad = [&](Tampered& world) {
            world.carried = [&](PlayerInventory& all) {
                auto& stack = all.slots[hotbar_first + 3];
                if (stack.empty()) return;
                if (unknown) stack.item = 65000;
                else stack.components = foreign;
            };
        };
        std::vector<Bytes> sent;
        const auto error = thrown([&] {
            turn(h, bad, {SetPlayerSlot{player, hotbar_first + 3, {items::stone, 7}}});
            sent = h.selected({h.packet("container_set_slot"), h.packet("container_set_content")});
            for (int i = 0; i < 25; ++i) turn(h, bad);
        });
        if (strict) {
            require(!error.empty(), "a test fails hard");
            continue;
        }
        require(error.empty() && reports.size() == 1 && reports.front().contains(unknown ? "circuit:item_65000" : "minecraft:stone"),
                std::format("one report with the item, {} of them: {}", reports.size(), error));
        require(sent.size() == 1, std::format("one update of the slot, not {}", sent.size()));
        auto opened = protocol::open_packet(sent.front()).value();
        auto& r = opened.fields;
        (void)r.varint().value();
        (void)r.varint().value();
        require(r.i16().value() == hotbar_first + 3, "the changed slot");
        if (unknown) require(r.varint().value() == 0 && !r.remaining(), "nothing for an item without a number");
        else require(r.varint().value() == 7 && r.varint().value() == h.item(items::stone) && r.varint().value() == 0 &&
                     r.varint().value() == 0 && !r.remaining(), "the item without components");
        require(h.selected({h.packet("container_set_slot"), h.packet("container_set_content")}).empty(), "nothing is sent again");
        require(!h.network.delivered(h.id).kicked, "the player stays");
    }
}

CIRCUIT_TEST("a block or chunk that no packet can hold is shown without its data") {
    for (auto version : releases) {
        std::vector<std::string> reports;
        const auto sink = [&](std::string_view text) { reports.emplace_back(text); };
        const auto broken_sign = [](Tampered& world) {
            world.tile = [](BlockEntity& e) {
                if (!e.sign) return;
                auto text = *e.sign;
                text.front.color = 99;
                e.sign = SignRecord(std::move(text));
            };
        };
        {
            Scene h(version);
            require(thrown([&] { turn(h, broken_sign, {h.cell({3, 0, 3}, "oak_sign")}); }) == "invalid sign", "a test fails hard");
        }
        Scene h(version, 1, sink);
        turn(h, broken_sign, {h.cell({3, 0, 3}, "oak_sign")});
        const auto tiles = h.selected({h.packet("block_entity_data")});
        require(tiles.size() == 1, "the sign is announced");
        auto opened = protocol::open_packet(tiles.front()).value();
        (void)opened.fields.i64().value();
        require(opened.fields.varint().value() == 7 && opened.fields.u8().value() == 10 && opened.fields.u8().value() == 0 &&
                !opened.fields.remaining(), "an empty compound");
        require(reports.size() == 1 && reports.front().contains("a sign"), "one report");

        const auto rejoin = [&](auto edit) {
            h.network.leave(h.id);
            h.join();
            h.read = 0;
            for (int i = 0; i < 40; ++i) turn(h, edit);
            require(!h.network.delivered(h.id).kicked, "the player stays");
            return h.selected({h.packet("level_chunk_with_light")}).size();
        };
        const auto whole = rejoin([](Tampered&) {});
        require(whole > 4 && reports.size() == 1, "a valid view");
        require(rejoin(broken_sign) == whole && reports.size() == 1, "the chunk of the sign arrives, reported already");
        const auto dark = rejoin([](Tampered& world) {
            world.cells = [](runtime::ColumnSnapshot& column) { if (column.key.pos == ChunkPos{1, 1}) column.light.emplace_back(), column.light.emplace_back(); };
        });
        require(dark == whole && reports.size() == 2, std::format("chunks without light, {} of {}", dark, whole));
        const auto absent = rejoin([](Tampered& world) {
            world.cells = [](runtime::ColumnSnapshot& column) { if (column.key.pos == ChunkPos{1, 1}) column.sections.pop_back(); };
        });
        require(absent + 1 == whole && reports.size() == 3, std::format("one chunk is missing, {} of {}", absent, whole));
    }
}

CIRCUIT_TEST("a recipe that no packet can hold is missing in the book of the client") {
    for (auto version : releases) for (bool strict : {true, false}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        auto book = std::make_shared<server::RecipeBook>(*data->recipe_book);
        auto& planks = book->recipes.at(book->by_id.at("minecraft:oak_planks"));
        planks.display.result.kind = server::SlotDisplay::Kind::tag;
        planks.display.result.tag.assign(40000, 'x');
        data->recipe_book = std::move(book);
        std::vector<std::string> reports;
        const auto sink = [&](std::string_view text) { reports.emplace_back(text); };
        const auto error = thrown([&] {
            Host h(version, portal_rules, nullptr, 0, true, data, false, 2, false, runtime::server_engine_factory(),
                   std::numeric_limits<std::size_t>::max(), view::ChunkProjection::current, {}, {}, {},
                   strict ? std::function<void(std::string_view)>{} : sink);
            h.join();
            h.tick();
            h.selected({});
            h.tick({SetPlayerSlot{player, 9, {items::oak_log, 3}}});
            for (int i = 0; i < 5; ++i) h.tick();
            require(!h.selected({h.packet("recipe_book_add")}).empty(), "the other recipes arrive");
            const auto before = reports.size();
            h.network.leave(h.id);
            h.join();
            for (int i = 0; i < 5; ++i) h.tick();
            require(reports.size() == before && !h.network.delivered(h.id).kicked, "the book is sent again");
        });
        if (strict) require(error.contains("string exceeds"), "a test fails hard: " + error);
        else require(error.empty() && reports.size() == 1 && reports.front().contains("The recipe book does not show it"),
                     std::format("one report, {} of them: {}", reports.size(), error));
    }
}

CIRCUIT_TEST("the names on a map that exceed a packet are left out") {
    for (auto version : releases) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        Host h(version, portal_rules, nullptr, 0, true, data);
        h.join();
        h.tick();
        h.tick({SetPlayerSlot{player, hotbar_first, {items::map, 1}}});
        h.input(h.play("use_item").varint(0).varint(1).f32(0).f32(0).take());
        h.tick();
        require(h.engine->map(0), "a map in the world");
        h.selected({});
        // A string tag of the network form: its type, length and characters.
        const auto name = [](std::size_t size) {
            std::vector<std::byte> bytes(size + 3, std::byte{'x'});
            bytes[0] = std::byte{8}, bytes[1] = std::byte(size >> 8), bytes[2] = std::byte(size & 255);
            return contracts::Blob(std::move(bytes));
        };
        for (std::size_t large : {std::size_t{20}, std::size_t{60000}}) {
            turn(h, [&](Tampered& world) {
                world.chart = [&](MapData& map) {
                    for (int i = 0; i < 200; ++i)
                        map.banners.push_back({{map.x_center - 50 + i % 100, 0, map.z_center + i / 100}, 0, name(i % 2 ? 5 : large)});
                };
            });
            const auto sent = h.selected({h.packet("map_item_data")});
            require(sent.size() == 1, std::format("{} updates of the map on {}", sent.size(), version));
            require(sent.front().size() < 200000, std::format("{} bytes on {}", sent.front().size(), version));
            auto opened = protocol::open_packet(sent.front()).value();
            auto& r = opened.fields;
            (void)r.varint().value(), (void)r.u8().value(), (void)r.boolean().value();
            require(r.boolean().value(), "markers");
            int named = 0;
            const auto count = r.varint().value();
            for (int i = 0; i < count; ++i) {
                (void)r.varint().value(), (void)r.u8().value(), (void)r.u8().value(), (void)r.u8().value();
                if (!r.boolean().value()) continue;
                ++named;
                require(protocol::nbt::read_network(r).has_value(), "a name");
            }
            require(count >= 200 && named == (large == 20 ? 200 : 100), std::format("{} names of {} on {}", named, count, version));
        }
    }
}

CIRCUIT_TEST("a trade that no packet can hold is offered without its data or not at all") {
    for (auto version : releases) for (bool unknown : {false, true}) for (bool strict : {true, false}) {
        std::vector<std::string> reports;
        const auto sink = [&](std::string_view text) { reports.emplace_back(text); };
        Scene h(version, 0, strict ? std::function<void(std::string_view)>{} : sink);
        Mirror client(h);
        const auto foreign = ComponentPatch::make(h.bundle.protocol == 769 ? 772 : 769, {{5, {std::byte{8}, std::byte{0}, std::byte{0}}}}, {}, {});
        h.run("fill -3 -1 -3 6 -1 6 stone");
        h.run("summon minecraft:villager 1.5 0 1.5 {VillagerData:{profession:\"minecraft:farmer\",level:1,type:\"minecraft:plains\"},NoAI:1b}");
        h.tick();
        client.read();
        require(client.bodies.size() == 1, "a visible villager");
        h.drain();
        int changed{};
        const auto bad = [&](Tampered& world) {
            world.change = [&](Entity& e) {
                if (e.kind != EntityKind::villager) return;
                for (auto& offer : e.edit_resident().profile.offers) {
                    ++changed;
                    if (unknown) offer.sell.item = 65000;
                    else offer.sell.components = foreign;
                }
            };
        };
        h.input(h.play("interact").varint(client.bodies.begin()->first).varint(0).varint(0).boolean(false).take());
        const auto error = thrown([&] { for (int i = 0; i < 25; ++i) turn(h, bad); });
        require(changed, "changed offers");
        if (strict) {
            require(!error.empty(), "a test fails hard");
            continue;
        }
        const auto what = std::format("{} on {}: {} {} {}", unknown, version, reports.size(), error, reports.empty() ? "" : reports.back());
        require(error.empty() && !h.network.delivered(h.id).kicked, "the server runs on, " + what);
        require(h.selected({h.packet("merchant_offers")}).size() == !unknown, "the offers, " + what);
        // Each item is reported on its own. One without a number takes all trades along.
        require(std::ranges::any_of(reports, [&](const auto& text) {
            return text.contains(unknown ? "the offers of a trader" : "It is shown without its data");
        }), "reports, " + what);
        const auto known = reports.size();
        for (int i = 0; i < 25; ++i) turn(h, bad);
        require(reports.size() == known, "reported once, " + what);
    }
}

CIRCUIT_TEST("a chunk whose biomes cannot be read is shown without them") {
    for (auto version : releases) {
        std::vector<std::string> reports;
        const auto broken = [](Tampered& world) {
            world.cells = [](runtime::ColumnSnapshot& column) {
                if (column.key.pos == ChunkPos{1, 1})
                    column.biomes = gameplay::ColumnBiomes::create(column.key.dimension, {"minecraft:nowhere"}, {}).value();
            };
        };
        const auto shown = [&](Scene& h, auto edit) {
            h.network.leave(h.id);
            h.join();
            h.read = 0;
            for (int i = 0; i < 40; ++i) turn(h, edit);
            return h.selected({h.packet("level_chunk_with_light")}).size();
        };
        Scene strict(version);
        const auto error = thrown([&] { (void)shown(strict, broken); });
        require(error == "view: missing saved biome", "a test fails hard: " + error);
        Scene h(version, 1, [&](std::string_view text) { reports.emplace_back(text); });
        const auto whole = shown(h, [](Tampered&) {});
        require(whole > 4 && reports.empty(), "a valid view");
        require(shown(h, broken) == whole && !h.network.delivered(h.id).kicked, "every chunk arrives");
        require(reports.size() == 1 && reports.front().contains("the biomes of a chunk"), std::format("{} reports", reports.size()));
    }
}

CIRCUIT_TEST("progress that no journal can hold is reported and does not stop the server") {
    for (auto version : releases) for (bool strict : {true, false}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        auto book = std::make_shared<server::RecipeBook>(*data->recipe_book);
        require(book->journal, "progress is saved");
        book->recipes.at(book->by_id.at("minecraft:oak_planks")).id = "minecraft:" + std::string(70000, 'x');
        data->recipe_book = std::move(book);
        std::vector<std::string> reports;
        const auto sink = [&](std::string_view text) { reports.emplace_back(text); };
        const auto error = thrown([&] {
            Host h(version, portal_rules, nullptr, 0, true, data, false, 2, false, runtime::server_engine_factory(),
                   std::numeric_limits<std::size_t>::max(), view::ChunkProjection::current, {}, {}, {},
                   strict ? std::function<void(std::string_view)>{} : sink);
            h.join();
            h.tick();
            h.tick({SetPlayerSlot{player, 9, {items::oak_log, 3}}});
            for (int i = 0; i < 5; ++i) h.tick();
            const auto saved = h.engine->player(player)->knowledge;
            h.tick({SetPlayerSlot{player, 10, {items::cobblestone, 3}}});
            for (int i = 0; i < 5; ++i) h.tick();
            require(!h.network.delivered(h.id).kicked && h.engine->player(player)->knowledge == saved, "the last saved progress stays");
        });
        if (strict) require(error.contains("player journal exceeds"), "a test fails hard: " + error);
        else require(error.empty() && reports.size() == 1 && reports.front().contains("The new progress is not saved"),
                     std::format("one report, {} of them: {}", reports.size(), error));
    }
}

CIRCUIT_TEST("a player who boards a vehicle at the edge of a frozen world leaves alone") {
    for (auto version : releases) for (bool frozen : {false, true}) {
        Scene h(version, 1);
        // The columns around the boat are too close to the border for tickets.
        constexpr double edge = 29'999'936;
        h.command("tp @s 29999935.5 0 0.5 0 0");
        for (int i = 0; i < 5; ++i) {
            h.tick();
            for (const auto& frame : h.selected({h.packet("player_position")}))
                h.confirm(protocol::open_packet(frame)->fields.varint().value());
            h.input(h.play("move_player_pos_rot").f64(edge - .5).f64(0).f64(.5).f32(0).f32(0).u8(1).take());
        }
        h.run("summon oak_boat 29999937.5 0 0.5");
        const auto born = h.look().born;
        require(born.size() == 1 && !h.network.delivered(h.id).kicked, "a boat in sight");
        h.input(h.play("interact").varint(born.front()).varint(0).varint(0).boolean(false).take());
        const auto error = thrown([&] {
            if (frozen) {
                Frozen world(h);
                // The server keeps the leave for the thaw.
                for (int i = 0; i < 3 && !h.network.delivered(h.id).kicked; ++i) world.turn();
                require(h.network.delivered(h.id).kicked.has_value(), "the player cannot be shown there");
                world.thaw();
            }
            for (int i = 0; i < 3; ++i) h.tick();
        });
        require(error.empty() && h.network.delivered(h.id).kicked, std::format("only the player leaves, frozen {}: {}", frozen, error));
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
