// SPDX-License-Identifier: AGPL-3.0-only
// The triggers of continuing movements, as both official servers fired them
// (phase3-20261223/packs/advancement_triggers): a probe is an advancement of
// one criterion, named after what it asks.
#include "avatar_fixture.hpp"
#include <filesystem>
#include <fstream>
#include <map>

namespace circuit::test::avatar {
namespace {

struct Probes {
    std::filesystem::path root;
    explicit Probes(const std::map<std::string, std::pair<std::string, std::string>>& probes) {
        auto path = (std::filesystem::temp_directory_path() / "circuit-triggers-XXXXXX").string();
        require(::mkdtemp(path.data()) != nullptr, "temporary pack");
        root = path;
        std::ofstream(root / "pack.mcmeta") << R"({"pack":{"pack_format":61,"supported_formats":[61,81],"description":"x"}})";
        const auto folder = root / "data" / "probe" / "advancement";
        std::filesystem::create_directories(folder);
        for (const auto& [name, probe] : probes)
            std::ofstream(folder / (name + ".json")) << R"({"criteria":{"c":{"trigger":"minecraft:)" << probe.first
                                                     << R"(","conditions":)" << probe.second << "}}}";
    }
    ~Probes() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }
};

struct Trial {
    std::unique_ptr<Host> h;
    int teleports{1};

    static std::optional<Trial> open(const char* version, const Probes& probes) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto jar = official_jar(bundle.protocol == 772 ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) return {};
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {probes.root}}).value());
        Trial t{std::make_unique<Host>(version, portal_rules, nullptr, 0, true, data, false, 2, true)};
        t.h->join();
        t.ticks(3);
        return t;
    }
    void ticks(int n) { while (n-- > 0) h->tick(); }
    void run(std::string_view command) {
        h->command(command);
        h->tick();
    }
    void teleport(std::string_view command) {
        run(command);
        h->confirm(++teleports);
        h->tick();
    }
    void move(double x, double y, double z, bool ground) {
        h->input(h->play("move_player_pos_rot").f64(x).f64(y).f64(z).f32(0).f32(0).u8(ground).take());
        h->tick();
    }
    bool has(const std::string& name) const {
        return h->engine->player(player)->knowledge.data().advancements.contains("probe:" + name);
    }
};

CIRCUIT_TEST("falls, levitation and journeys fire their triggers with where they began") {
    const Probes probes({
        {"fall", {"fall_from_height", "{}"}},
        {"fall_five", {"fall_from_height", R"({"distance":{"y":{"min":5}}})"}},
        {"fall_twenty", {"fall_from_height", R"({"distance":{"y":{"min":20}}})"}},
        {"fall_top", {"fall_from_height", R"({"start_position":{"position":{"y":{"min":8}}}})"}},
        {"fall_step", {"fall_from_height", R"({"start_position":{"position":{"y":{"min":7}}}})"}},
        {"float", {"levitation", "{}"}},
        {"float_long", {"levitation", R"({"duration":{"min":20}})"}},
        {"float_high", {"levitation", R"({"distance":{"y":{"min":3}}})"}},
        {"nether", {"nether_travel", R"({"distance":{"horizontal":{"min":100}}})"}},
        {"nether_far", {"nether_travel", R"({"distance":{"horizontal":{"min":200}}})"}},
        {"dimension", {"changed_dimension", R"({"to":"minecraft:the_nether"})"}},
    });
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto t = Trial::open(version, probes);
        if (!t) continue;
        require(!t->has("dimension"), "entering the world is no journey");
        t->teleport("tp @s 0.5 8 0.5");
        for (int y = 7; y > 0; --y) {
            t->move(.5, y, .5, false);
            require(!t->has("fall"), "no trigger in the air");
        }
        t->move(.5, 0, .5, true);
        t->ticks(1);
        require(t->has("fall") && t->has("fall_five") && !t->has("fall_twenty"), "the fall counts when it ends");
        // The recorded 8 block drop did not match a start at its top.
        require(!t->has("fall_top") && t->has("fall_step"), "the fall starts after its first step");

        t->run("effect give @s levitation 3 1");
        require(t->has("float") && !t->has("float_long"), "levitation fires from its first tick");
        int ticks = 0;
        while (!t->has("float_long") && ticks < 60) {
            t->ticks(1);
            ++ticks;
        }
        require(ticks >= 19 && ticks <= 21 && !t->has("float_high"), "the duration counts from the effect: " + std::to_string(ticks));
        t->move(.5, 3.5, .5, false);
        require(t->has("float_high"), "the distance counts from where it began");

        t->run("effect clear @s");
        t->move(.5, 0, .5, true);
        t->teleport("execute in the_nether run tp @s 2 70 2");
        require(t->has("dimension") && !t->has("nether"), "not on the way out");
        t->teleport("execute in overworld run tp @s 150 0 0");
        require(t->has("nether") && !t->has("nether_far"), "back in the overworld, 150 blocks from the start");
    }
}

CIRCUIT_TEST("blocks a player is inside and honey beside it fire their triggers") {
    const Probes probes({
        {"inside", {"enter_block", R"({"block":"minecraft:honey_block"})"}},
        {"stone", {"enter_block", R"({"block":"minecraft:stone"})"}},
        {"slide", {"slide_down_block", R"({"block":"minecraft:honey_block"})"}},
        {"slide_slime", {"slide_down_block", R"({"block":"minecraft:slime_block"})"}},
    });
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto t = Trial::open(version, probes);
        if (!t) continue;
        t->run("fill 2 0 2 2 19 2 honey_block");
        t->teleport("tp @s 3.3 18 2.5");
        t->move(3.3, 17.9, 2.5, false);
        t->move(3.3, 17.8, 2.5, false);
        require(!t->has("inside"), "beside the cell");
        for (int i = 0; i < 25; ++i) t->move(3.3, 17.7 - .1 * i, 2.5, false);
        require(!t->has("slide"), "no slide without touching the honey");
        while (t->h->engine->time() % 20 != 1) t->ticks(1);
        t->move(3.24, 15, 2.5, false);
        require(t->has("inside") && !t->has("stone"), "in the honey's cell");
        int ticks = 0;
        while (!t->has("slide") && ticks < 40) {
            t->move(3.24, 14.9 - .1 * std::min(ticks, 5), 2.5, false); // staying beside it counts too
            ++ticks;
        }
        // Only on a tick of the clock that 20 divides.
        require(t->has("slide") && ticks <= 21 && t->h->engine->time() % 20 <= 1 && ticks >= 17 && !t->has("slide_slime"),
                "slides on the clock: " + std::to_string(t->h->engine->time()));
    }
}

CIRCUIT_TEST("a beacon that gains levels fires its trigger for the players around it") {
    const Probes probes({
        {"any", {"construct_beacon", "{}"}},
        {"one", {"construct_beacon", R"({"level":1})"}},
        {"more", {"construct_beacon", R"({"level":{"min":2}})"}},
    });
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto t = Trial::open(version, probes);
        if (!t) continue;
        const auto cycles = [&](int n) {
            for (; n > 0; --n) {
                do t->ticks(1);
                while (t->h->engine->time() % 80 != 2);
            }
        };
        t->run("fill 7 2 7 9 2 9 iron_block");
        // The recorded edge: the box of a player at x 18.31 beside a beacon at
        // x 8 stays outside, at 18.2 it reaches in.
        t->teleport("tp @s 18.31 0 8.5");
        t->run("setblock 8 3 8 beacon");
        cycles(2);
        require(!t->has("any"), "outside by a hundredth");
        t->teleport("tp @s 18.2 0 8.5");
        cycles(2);
        require(!t->has("any"), "the same level is no news");
        t->run("setblock 8 3 8 air");
        t->run("setblock 8 3 8 beacon");
        cycles(2);
        require(t->has("any") && t->has("one") && !t->has("more"), "one level");
        t->run("fill 6 1 6 10 1 10 iron_block");
        cycles(2);
        require(t->has("more"), "a second level");
    }
}

CIRCUIT_TEST("item conditions of advancements read components and parts of them") {
    const auto holds = [](std::string_view item) { return std::string(R"({"items":[)") + std::string(item) + "]}"; };
    const Probes probes({
        {"silk", {"inventory_changed", holds(R"({"predicates":{"minecraft:enchantments":[{"enchantments":"minecraft:silk_touch","levels":{"min":1}}]}})")}},
        {"sharp", {"inventory_changed", holds(R"({"predicates":{"minecraft:enchantments":[{"enchantments":"minecraft:sharpness"}]}})")}},
        {"silk_two", {"inventory_changed", holds(R"({"predicates":{"minecraft:enchantments":[{"enchantments":"minecraft:silk_touch","levels":2}]}})")}},
        {"any", {"inventory_changed", holds(R"({"predicates":{"minecraft:enchantments":[{}]}})")}},
        {"record", {"inventory_changed", holds(R"({"predicates":{"minecraft:jukebox_playable":{}}})")}},
        {"worn", {"inventory_changed", holds(R"({"components":{"minecraft:damage":5}})")}},
        {"whole", {"inventory_changed", holds(R"({"items":"minecraft:iron_pickaxe","components":{"minecraft:damage":0}})")}},
        {"left", {"inventory_changed", holds(R"({"predicates":{"minecraft:damage":{"durability":{"max":245}}}})")}},
        {"marked", {"inventory_changed", holds(R"({"predicates":{"minecraft:custom_data":"{a:{b:1}}"}})")}},
        {"marked_other", {"inventory_changed", holds(R"({"predicates":{"minecraft:custom_data":"{a:{b:2}}"}})")}},
    });
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto t = Trial::open(version, probes);
        if (!t) continue;
        const auto give = [&](std::string_view item) {
            t->run("item replace entity @s hotbar.0 with " + std::string(item));
            t->ticks(2);
        };
        give("minecraft:iron_pickaxe");
        require(t->has("whole") && !t->has("any") && !t->has("silk") && !t->has("worn") && !t->has("left") && !t->has("record") &&
                !t->has("marked"), "a plain tool");
        give("minecraft:iron_pickaxe[minecraft:damage=5,minecraft:custom_data={a:{b:1,c:2}}]");
        require(t->has("worn") && t->has("left") && t->has("marked") && !t->has("marked_other"), "wear and data");
        give(t->h->bundle.protocol == 772 ? "minecraft:iron_pickaxe[minecraft:enchantments={silk_touch:1}]"
                                          : "minecraft:iron_pickaxe[minecraft:enchantments={levels:{silk_touch:1}}]");
        require(t->has("silk") && t->has("any") && !t->has("sharp") && !t->has("silk_two"), "one enchantment");
        give("minecraft:music_disc_cat");
        require(t->has("record"), "a default component");
    }
}

} // namespace
} // namespace circuit::test::avatar
