// SPDX-License-Identifier: AGPL-3.0-only
#include "advancement_trial.hpp"
#include "../oracle/oracle_engine.hpp"
#include <circuit/gameplay/actor_items.hpp>
#include <circuit/contracts/replay.hpp>

// Commands compute slot contents before the tick runs. A death or a gift of
// the same tick must neither double nor lose a stack, in either order, and the
// oracle must agree on the outcome.
namespace circuit::test::avatar {
namespace {
constexpr const char* versions[]{"java-1.21.4", "java-1.21.8"};
constexpr BlockPos barrel{3, 0, 2};

struct Pack {
    std::filesystem::path root;
    Pack() {
        auto path = (std::filesystem::temp_directory_path() / "circuit-races-XXXXXX").string();
        require(::mkdtemp(path.data()) != nullptr, "temporary pack");
        root = path;
        std::ofstream(root / "pack.mcmeta") << R"({"pack":{"pack_format":61,"supported_formats":[61,81],"description":"x"}})";
        const auto tables = root / "data" / "probe" / "loot_table", functions = root / "data" / "probe" / "function";
        std::filesystem::create_directories(tables);
        std::filesystem::create_directories(functions);
        std::ofstream(tables / "dirt.json")
            << R"({"pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:dirt","functions":[{"function":"minecraft:set_count","count":4}]}]}]})";
        const auto add = [&](const char* name, std::string_view body) { std::ofstream(functions / (std::string(name) + ".mcfunction")) << body; };
        add("clear", "clear Alice dirt 7\n");
        add("move", "item replace block 3 0 2 container.0 from entity Alice hotbar.0\nitem replace entity Alice hotbar.0 with air\n");
        add("shift", "item replace entity Alice inventory.5 from entity Alice hotbar.0\nitem replace entity Alice hotbar.0 with air\n");
        add("actor", "item replace entity @e[type=zombie,limit=1] weapon.mainhand from entity Alice hotbar.0\nitem replace entity Alice hotbar.0 with air\n");
        add("set", "item replace entity Alice hotbar.0 with diamond 2\n");
        add("give_clear", "give Alice dirt 4\nclear Alice dirt 7\n");
        add("clear_give", "clear Alice dirt 7\ngive Alice dirt 4\n");
        add("hurt_clear", "damage Alice 1 minecraft:generic\nclear Alice iron_helmet\n");
    }
    ~Pack() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }
    std::shared_ptr<const server::ServerData> load(const char* version) const {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        auto result = server::load_server_data(bundle, {{}, {root}});
        require(result.has_value(), result ? "" : result.error());
        return std::make_shared<const server::ServerData>(std::move(*result));
    }
};

struct Race {
    std::shared_ptr<const server::ServerData> data;
    std::unique_ptr<Host> h;
    std::map<std::uint16_t, int> worn, lying, stored; // stacks on the player, on the ground and elsewhere
    bool dead{};

    Race(const char* version, std::shared_ptr<const server::ServerData> loaded, std::uint8_t mode = 0)
        : data(std::move(loaded)), h(full_host(version, data)) {
        h->join();
        for (int i = 0; i < 3; ++i) h->tick();
        std::vector<CommandBody> start{SetGameRule{"doImmediateRespawn", 0}, SetGameRule{"doMobSpawning", 0}, SetDifficulty{2},
                                       place(barrel, blocks::barrel(Direction::north))};
        for (std::uint8_t i = 36; i < 45; ++i) start.push_back(SetPlayerSlot{player, i, {items::dirt, 5}});
        start.push_back(SetPlayerSlot{player, 9, {items::stone, 3}});
        start.push_back(SetPlayerSlot{player, 5, {items::iron_helmet, 1}});
        h->tick(std::move(start));
        h->command("summon zombie 6.5 0 6.5 {NoAI:1b}");
        if (mode) h->command("gamemode creative");
        for (int i = 0; i < 3; ++i) h->tick();
    }
    // What the planner makes of "damage Alice 1000 minecraft:out_of_world".
    void die() {
        StoredPlacement wound{{1, 1, 1}, {1, 1, 1}, 0, false, {}, {}};
        wound.return_only = true;
        wound.operation = WorldOperation{DamageAction{{{}, player.hi, player.lo, level}, 1000.f, "minecraft:out_of_world"}};
        h->queue.admit(std::move(wound)).value();
    }
    void act(std::string_view command) {
        h->command(command);
        h->sessions.process(h->network, h->out, *h->engine);
    }
    void finish() {
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        options.data = data->game;
        const auto before = h->engine->dump();
        const auto reference = oracle::oracle_engine_factory()(h->bundle, 7, options, &before);
        h->sessions.process(h->network, h->out, *h->engine);
        h->sessions.prepare_tick(*h->engine);
        const auto commands = h->queue.drain();
        const TickInput input{h->engine->time(), commands};
        require(decode_tick_input(encode_tick_input(input)) == input, "the log holds every write");
        h->engine->advance(commands);
        reference->advance(commands);
        require(h->engine->dump() == reference->dump(), "the oracle agrees");
        h->sessions.publish(*h->engine, h->out);
        h->out.flush();
        const auto state = h->engine->dump();
        const auto& body = *std::ranges::find(state.players, player, &PlayerInventory::player);
        dead = body.avatar->living.dead;
        for (const auto& stack : body.slots) if (!stack.empty()) worn[stack.item] += stack.count;
        for (const auto& e : state.overworld().entities) {
            if (e.kind == EntityKind::item) lying[e.item().stack.item] += e.item().stack.count;
            else if (const auto held = actor_item(e, 98); held && !held->empty()) stored[held->item] += held->count;
        }
        for (const auto& [at, box] : state.overworld().block_entities)
            for (const auto& stack : box.slots) if (!stack.empty()) stored[stack.item] += stack.count;
    }
    // The readable part of the last chat line.
    std::string said() {
        h->out.flush();
        const auto lines = h->selected({h->packet("system_chat")});
        std::string text;
        if (!lines.empty())
            for (const auto byte : lines.back())
                if (const auto c = static_cast<char>(byte); c >= ' ' && c <= '~') text += c;
        return text;
    }
    int all(std::uint16_t item) { return worn[item] + lying[item] + stored[item]; }
    int carried() const {
        int sum = 0;
        for (const auto& [item, count] : worn) sum += count;
        return sum;
    }
    std::string text() {
        return std::to_string(worn[items::dirt]) + "/" + std::to_string(lying[items::dirt]) + "/" + std::to_string(stored[items::dirt]) +
               " dirt, " + std::to_string(all(items::stone)) + " stone, " + std::to_string(all(items::diamond)) + " diamond";
    }
};

CIRCUIT_TEST("clearing or copying beside a death of the same tick neither doubles nor loses a stack") {
    const Pack pack;
    for (auto version : versions) {
        const auto data = pack.load(version);
        for (const std::string command : {"clear @s dirt 7", "function probe:clear", "function probe:move", "function probe:shift",
                                          "function probe:actor", "item replace block 3 0 2 container.0 from entity @s hotbar.0",
                                          "item replace entity @s inventory.5 from entity @s hotbar.0",
                                          "item replace entity @s hotbar.1 with diamond 2", "function probe:set"})
            for (const bool first : {true, false}) {
                Race r(version, data);
                if (first) r.act(command);
                if (first) require(r.h->queue.size() > 0, command + ": queued; " + r.said());
                r.die();
                if (!first) r.act(command);
                r.finish();
                const auto label = command + (first ? " first: " : " last: ") + r.text();
                require(r.dead, label);
                require(r.carried() == 0, label + ": nothing stays with the dead");
                require(r.all(items::stone) == 3 && r.all(items::iron_helmet) == 1, label);
                const bool clears = command.contains("clear"), sets = command.contains("diamond") || command.contains("set"),
                           copies = command.starts_with("item") && command.contains("from");
                const int dirt = !first ? 45 : clears ? 38 : sets ? 40 : copies ? 50 : 45;
                require(r.all(items::dirt) == dirt, label);
                require(r.all(items::diamond) == (first && sets ? 2 : 0), label);
                const bool away = command.ends_with("move") || command.ends_with("actor") || command.contains(" block ");
                require(r.stored[items::dirt] == (first && away ? 5 : 0), label + ": what was moved away in time");
            }
    }
}

CIRCUIT_TEST("a creative slot set beside a death of the same tick stays off the dead player") {
    const Pack pack;
    for (auto version : versions) for (const bool first : {true, false}) {
        Race r(version, pack.load(version), 1);
        require(r.h->engine->player(player)->avatar->game_mode == 1, "creative");
        const auto set = [&] {
            r.h->give(37, items::diamond, 2);
            r.h->sessions.process(r.h->network, r.h->out, *r.h->engine);
        };
        if (first) set();
        r.die();
        if (!first) set();
        r.finish();
        require(r.dead && r.carried() == 0 && r.all(items::diamond) == (first ? 2 : 0) && r.all(items::dirt) == (first ? 40 : 45), r.text());
    }
}

CIRCUIT_TEST("clearing beside a gift of the same tick keeps the gift") {
    const Pack pack;
    for (auto version : versions) {
        const auto data = pack.load(version);
        for (const std::string clear : {"clear @s dirt 7", "function probe:clear"}) for (const bool first : {true, false}) {
            Race r(version, data);
            if (first) r.act(clear);
            r.act("loot give @s loot probe:dirt");
            if (!first) r.act(clear);
            r.finish();
            // The gift fills up the first stack. A clear computed before it
            // no longer fits that stack and leaves it alone.
            const auto label = clear + (first ? " first: " : " last: ") + r.text();
            require(!r.dead && (first ? r.worn[items::dirt] == 42 : r.worn[items::dirt] == 49 || r.worn[items::dirt] == 47 || r.worn[items::dirt] == 42), label);
            require(r.all(items::stone) == 3, label);
        }
        for (const char* both : {"function probe:give_clear", "function probe:clear_give"}) {
            Race r(version, data);
            r.act(both);
            r.finish();
            require(r.worn[items::dirt] == 42, both + (": " + r.text()));
        }
        Race r(version, data);
        r.act("function probe:hurt_clear");
        r.finish();
        require(r.all(items::iron_helmet) == 0, "wear in between does not keep armor: " + std::to_string(r.h->queue.size()));
    }
}
} // namespace
} // namespace circuit::test::avatar
