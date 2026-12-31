// SPDX-License-Identifier: AGPL-3.0-only
#include "roses.hpp"
#include "rig.hpp"
#include "../support/check.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/spawner.hpp>
#include <algorithm>
#include <format>

namespace circuit::test::soak {
namespace {
constexpr BlockPos cell{8, Rig::floor, 8};
constexpr Vec3 middle{8.5, Rig::floor, 8.5};

struct Garden {
    Script script;
    Tally tally;
    std::unique_ptr<Rig> rig;

    explicit Garden(const std::string& version) {
        script.version = version;
        script.seed = 17;
        script.every = 20;
        rig = std::make_unique<Rig>(script, tally);
        rig->run("Alice join");
        rig->run("wait 2");
        for (const auto* line : {"gamerule doMobSpawning false", "gamerule naturalRegeneration false", "time set midnight",
                                 "gamemode creative Alice", "tp Alice 14.5 -60 2.5"}) op(line);
        rig->run("wait 1");
    }
    void op(std::string command) { rig->run("Alice op " + command); }
    void wait(int ticks) { rig->run(std::format("wait {}", ticks)); }
    std::optional<Entity> find(EntityKind kind) const {
        for (const auto& e : rig->near(DimensionId::overworld, middle, 32)) if (e.kind == kind) return e;
        return std::nullopt;
    }
    std::string block() const {
        const auto state = rig->engine().block(DimensionId::overworld, cell).value();
        const auto kind = state.is_air() ? std::nullopt : registry::block_of(state.registry_state());
        return kind ? std::string(registry::game_name(*kind)) : "air";
    }
    void close() {
        rig->finish();
        if (rig->mismatch()) throw std::runtime_error(rig->mismatch()->what());
    }
};

// The time left of the wither effect; 0: none.
int left(const std::vector<effects::Effect>& list) {
    const auto found = std::ranges::find(list, effects::id("wither").value(), &effects::Effect::id);
    return found == list.end() ? 0 : found->levels.front().duration;
}

void creatures(const std::string& version) {
    Garden g(version);
    g.op("summon cow 8.5 -60 8.5 {NoAI:1b}");
    g.wait(1);
    g.op("setblock 8 -60 8 wither_rose");
    // In the flower the effect starts anew each tick, and each time it
    // acts; the protection after a wound leaves one point every ten ticks.
    for (int tick = 1; tick <= 60; ++tick) {
        g.wait(1);
        const auto cow = g.find(EntityKind::cow);
        require(cow && left(cow->animal_effects()) == 40, std::format("the effect in tick {}", tick));
        require(cow->animal_health() == 10.f - static_cast<float>((tick + 8) / 10), std::format("the health in tick {}", tick));
    }
    g.op("setblock 8 -60 8 air");
    for (int tick = 1; tick <= 41; ++tick) {
        g.wait(1);
        const auto cow = g.find(EntityKind::cow);
        require(cow && left(cow->animal_effects()) == std::max(0, 40 - tick) && cow->animal_health() == 4.f, "the effect runs out");
    }
    g.op("kill @e[type=cow]");
    for (const auto* kind : {"wither", "wither_skeleton", "zombie", "allay", "cod", "endermite", "horse"}) {
        g.op(std::format("summon {} 8.5 -60 8.5 {{NoAI:1b}}", kind));
        g.wait(1);
        g.op("setblock 8 -60 8 wither_rose");
        g.wait(2);
        const auto body = g.find(spawner_kind(std::format("minecraft:{}", kind)).value());
        const auto name = std::string_view(kind);
        require(body && (left(body->animal_effects()) == 40) != name.starts_with("wither"), std::string(kind) + " in a wither rose");
        g.op("setblock 8 -60 8 air");
        g.op(std::format("kill @e[type={}]", kind));
        g.wait(1);
    }
    g.op("difficulty peaceful");
    g.op("summon cow 8.5 -60 8.5 {NoAI:1b}");
    g.op("setblock 8 -60 8 wither_rose");
    g.wait(5);
    require(!left(g.find(EntityKind::cow)->animal_effects()), "no effect in Peaceful");
    g.close();
}

void players(const std::string& version) {
    for (const auto* mode : {"survival", "adventure", "creative", "spectator", "peaceful"}) {
        const std::string_view name = mode;
        Garden g(version);
        g.op("setblock 8 -60 8 wither_rose");
        if (name == "peaceful") g.op("difficulty peaceful");
        g.op(std::format("gamemode {} Alice", name == "peaceful" ? "survival" : mode));
        g.op("tp Alice 8.5 -60 8.5");
        g.wait(30);
        const auto body = g.rig->avatar(g.rig->puppets()[0]);
        const bool harmed = name == "survival" || name == "adventure";
        require(body && (left(body->living.effects) >= 39) == (harmed || name == "creative"), std::string(mode) + ": the effect");
        require((body->living.health < 20) == harmed, std::string(mode) + ": the health");
        g.close();
    }
}

void kills(const std::string& version) {
    struct Kill {
        std::string_view name, ground, in, kind;
        std::vector<std::string_view> blows; // "" waits 15 ticks, "later" 120
        bool planted, dropped, griefing{true};
    };
    const std::string_view by_wither = "damage V 1000 mob_attack by @e[type=wither,limit=1]", wound = "damage V 1 mob_attack by @e[type=wither,limit=1]",
                           by_husk = "damage V 1 mob_attack by @e[type=husk,limit=1]", end = "damage V 1000 generic";
    const std::vector<Kill> cases{
        {"grass", "grass_block", "air", "cow", {by_wither}, true, false},
        {"no griefing", "grass_block", "air", "cow", {by_wither}, false, true, false},
        {"stone", "stone", "air", "cow", {by_wither}, false, true},
        {"netherrack", "netherrack", "air", "cow", {by_wither}, true, false},
        {"short grass", "grass_block", "short_grass", "cow", {by_wither}, false, true},
        {"snow", "grass_block", "snow", "cow", {by_wither}, false, true},
        {"zombie", "grass_block", "air", "zombie", {by_wither}, true, false},
        {"cod", "grass_block", "air", "cod", {by_wither}, true, false},
        {"endermite", "grass_block", "air", "endermite", {by_wither}, true, false},
        {"player", "grass_block", "air", "player", {by_wither}, true, false},
        {"something else kills", "grass_block", "air", "cow", {wound, "", end}, true, false},
        {"something else kills a zombie", "grass_block", "air", "zombie", {wound, "", end}, true, false},
        {"something else kills a player", "grass_block", "air", "player", {wound, "", end}, true, false},
        {"something else kills later", "grass_block", "air", "cow", {wound, "later", end}, false, false},
        {"/kill", "grass_block", "air", "cow", {wound, "", "kill V"}, true, false},
        {"/kill of a zombie", "grass_block", "air", "zombie", {wound, "", "kill V"}, true, false},
        {"/kill of an endermite", "grass_block", "air", "endermite", {wound, "", "kill V"}, true, false},
        {"another creature wounds as well", "grass_block", "air", "cow", {wound, "", by_husk, "", end}, false, false},
        {"another creature wounds a zombie as well", "grass_block", "air", "zombie", {wound, "", by_husk, "", end}, false, false},
        {"a player kills", "grass_block", "air", "cow", {wound, "", "damage V 1000 player_attack by Alice"}, false, false},
        {"a player wounds, a wither kills", "grass_block", "air", "cow", {"damage V 1 player_attack by Alice", "", by_wither}, false, false},
        {"a player wounds, a wither kills later", "grass_block", "air", "cow", {"damage V 1 player_attack by Alice", "later", by_wither}, true, false},
        {"a zombie kills", "grass_block", "air", "cow", {"damage V 1000 mob_attack by @e[type=husk,limit=1]"}, false, false},
    };
    for (const auto& c : cases) {
        Garden g(version);
        g.op(std::format("gamerule mobGriefing {}", c.griefing));
        g.op("gamerule doMobLoot false");
        g.op(std::format("fill 6 -61 6 10 -61 10 {}", c.ground));
        if (c.in != "air") g.op(std::format("setblock 8 -60 8 {}", c.in));
        g.op("summon wither 2.5 -60 14.5 {NoAI:1b}");
        g.op("summon husk 14.5 -60 14.5 {NoAI:1b}");
        if (c.kind == "player") {
            g.op("gamemode survival Alice");
            g.op("tp Alice 8.5 -60 8.5");
        } else g.op(std::format("summon {} 8.5 -60 8.5 {{NoAI:1b,Tags:[\"v\"]}}", c.kind));
        g.wait(2);
        for (const auto blow : c.blows) {
            if (blow.empty() || blow == "later") {
                g.wait(blow.empty() ? 15 : 120);
                continue;
            }
            auto line = std::string(blow);
            line.replace(line.find('V'), 1, c.kind == "player" ? "Alice" : "@e[tag=v,limit=1]");
            g.op(line);
        }
        g.wait(1);
        const auto item = std::ranges::any_of(g.rig->near(DimensionId::overworld, middle, 4), [](const Entity& e) {
            return e.kind == EntityKind::item && e.item().stack.item == items::wither_rose;
        });
        require((g.block() == "wither_rose") == c.planted && item == c.dropped,
                std::format("{}: {} stands, {}", c.name, g.block(), item ? "a rose lies there" : "no rose lies there"));
        g.close();
    }
}
// The blast of a skull follows its wound: it breaks a rose that stands, whose
// item stays, and without mobGriefing it leaves the item alone.
void skulls(const std::string& version) {
    for (const bool griefing : {true, false}) {
        Garden g(version);
        g.op(std::format("gamerule mobGriefing {}", griefing));
        g.op("gamerule doMobLoot false");
        g.op("summon wither 14.5 -60 14.5 {NoAI:1b,UUID:[I;1,2,3,4]}");
        g.op("summon chicken 8.5 -60 8.5 {NoAI:1b}");
        g.wait(2);
        g.op("summon wither_skull 5.5 -59.8 8.5 {Motion:[0.6d,0d,0d],Owner:[I;1,2,3,4]}");
        g.wait(30);  // the flight, and the 20 ticks in which the body falls
        const auto near = g.rig->near(DimensionId::overworld, middle, 6);
        require(!std::ranges::contains(near, EntityKind::chicken, &Entity::kind) && g.block() == "air" &&
                std::ranges::count_if(near, [](const Entity& e) {
                    return e.kind == EntityKind::item && e.item().stack.item == items::wither_rose;
                }) == 1, std::format("a skull leaves the rose as an item, mobGriefing {}", griefing));
        g.close();
    }
}
} // namespace

void wither_roses(const std::string& version) {
    creatures(version);
    players(version);
    kills(version);
    skulls(version);
}

} // namespace circuit::test::soak
