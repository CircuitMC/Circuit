// SPDX-License-Identifier: AGPL-3.0-only
// Who may go to bed, as both official servers answered (probe
// travel/neighbors): monsters near the pillow, the player's distance, blocks
// above the bed and the hour.
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "recorded.hpp"
#include <circuit/gameplay/spawner.hpp>
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
using recorded::Json;
constexpr PlayerKey sleeper{1, 5};
constexpr BlockPos foot{7, -60, 8}, head{8, -60, 8};

struct Bedroom {
    const VersionBundle& bundle;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;
    std::string refused{"unknown name"};

    explicit Bedroom(const std::string& version) : bundle(**BundleRegistry::select_for_replay("java-" + version, portal_rules)) {
        WorldDump start;
        start.entity_namespace = circuit::entity::Uuid{179, 77};
        start.next_entity_id = 1;
        open(start);
        step({ticket(1, {0, 0}, 3), SetGameRule{"doDaylightCycle", 0}, SetGameRule{"doWeatherCycle", 0},
              SetGameRule{"doMobSpawning", 0}, SetDayTime{18000}});
        std::vector<CommandBody> room;
        for (int x = -2; x <= 30; ++x)
            for (int z = -2; z <= 30; ++z) room.push_back(place({x, -61, z}, blocks::stone()));
        step(std::move(room));
        step({place(foot, half("foot")), place(head, half("head"))});
    }
    static BlockState half(const char* part) { return registry_block("red_bed", {{"facing", "east"}, {"part", part}}); }
    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 41, {}, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, {}, &state);
    }
    void step(std::vector<CommandBody> bodies = {}, DimensionId level = DimensionId::overworld) {
        const auto input = admit(std::move(bodies), [level](auto) { return level; });
        strict->advance(input);
        oracle->advance(input);
        require(strict->trace() == oracle->trace() && digest(strict->dump()) == digest(oracle->dump()), "both engines agree");
    }
    // False for a kind that needs more than a place to exist.
    bool guest(const std::string& kind, Vec3 at) {
        auto state = strict->dump();
        std::optional<EntityKind> named;
        for (int i = 1; i < circuit::gameplay::entity_kind_count && !named; ++i)
            if (circuit::gameplay::entity_kind_name(static_cast<EntityKind>(i)) == "minecraft:" + kind) named = static_cast<EntityKind>(i);
        if (!named) return false;
        auto& e = state.level(DimensionId::overworld).entities.emplace_back(*named);
        e.position = at;
        e.assign_spawn_id({state.next_entity_id++});
        e.uuid = {21, e.id.value};
        if (e.kind == EntityKind::endermite) e.seeded = true;
        try {
            open(state);
        } catch (const std::exception& e) {
            refused = e.what();
            return false;
        }
        return true;
    }
    // One click on the bed from `at`, as the probe writes the answer. All in
    // one turn, before the creatures could move.
    std::string click(Vec3 at, std::uint8_t mode = 0) {
        step({PlayerPresence{sleeper, at}, PlayerMode{sleeper, mode}, PlayerMove{sleeper, at, 0, 30, true},
              PlayerUse{sleeper, 36, foot, Direction::north, Direction::south, Direction::south, false, mode != 1, 3, 3}});
        const auto state = strict->dump();
        const auto& a = state.players.front().avatar.value();
        return std::format("{}{}", a.sleeping_at ? "asleep" : "awake", a.respawn && a.respawn->position == head ? " bound" : "");
    }
};

// Until 1.21.4 the save names each coordinate, and the probe keeps the first one.
std::string answer(const Json& row) {
    const auto& kept = recorded::at(row, "bound");
    const auto* point = kept.find("pos");
    const auto x = point ? point->items().at(0).as_number() : kept.as_number();
    return std::format("{}{}", recorded::at(row, "asleep").as_bool() ? "asleep" : "awake", x == head.x ? " bound" : "");
}

CIRCUIT_TEST("beds refuse and accept the same players as both official servers") {
    constexpr Vec3 before{7.5, -60, 6.5}, near{11.5, -60, 8.5};
    for (const std::string version : {"1.21.4", "1.21.8"}) {
        int compared = 0;
        std::string wrong;
        recorded::each("travel/neighbors", version, [&](const std::string& name, const Json& value) {
            std::istringstream words(name);
            std::string word, axis;
            words >> word;
            std::string result, expected;
            Vec3 at = before;
            if (word == "kind" || word == "edge" || word == "small") {
                std::string kind = word == "small" ? "silverfish" : "zombie";
                Vec3 guest = near;
                if (word == "kind") words >> kind;
                else {
                    if (word == "small") words >> word;
                    double d{};
                    words >> axis >> d;
                    guest = {8.5, -60, 8.5};
                    (axis == "x" ? guest.x : axis == "y" ? guest.y : guest.z) += d;
                }
                Bedroom world(version);
                expected = answer(value);
                if (!world.guest(kind, guest)) {
                    if (expected != "asleep bound") wrong += std::format("\n  {} {}: no such creature, {}", version, name, world.refused);
                    return;
                }
                result = world.click(at);
            } else if (word == "standing") {
                Bedroom world(version);
                words >> word >> at.x >> at.y >> at.z;
                for (int y = -60; y < at.y; ++y) world.step({CommandBody{place(block_of({at.x, double(y), at.z}), blocks::stone())}});
                result = world.click(at);
                expected = answer(value.items().front());
            } else if (const auto over = name.find(" over "); over != name.npos && !name.starts_with("white_bed")) {
                Bedroom world(version);
                world.step({CommandBody{place((name.ends_with("foot") ? foot : head).relative(Direction::up), recorded::block(name.substr(0, over)))}});
                result = world.click(at);
                expected = answer(value);
            } else if (word == "clear") {
                int hour{};
                words >> word >> hour;
                Bedroom world(version);
                world.step({CommandBody{SetDayTime{hour}}});
                result = world.click(at);
                expected = answer(value);
            } else {
                return;
            }
            ++compared;
            if (result != expected) wrong += std::format("\n  {} {}: {}, recorded {}", version, name, result, expected);
        });
        require(wrong.empty(), wrong);
        require(compared > 170, std::format("{} cases", compared));
    }
}

CIRCUIT_TEST("a zombified piglin keeps only the player awake at whom it is angry, and nothing a creative player") {
    for (const std::string version : {"1.21.4", "1.21.8"}) {
        Bedroom world(version);
        require(world.guest("zombified_piglin", {11.5, -60, 8.5}), "a piglin: " + world.refused);
        auto state = world.strict->dump();
        auto& angry = state.level(DimensionId::overworld).entities.back().piglin();
        angry.angry_at = PlayerKey{3, 3};
        angry.anger_time = 600;
        world.open(state);
        require(world.click({7.5, -60, 6.5}) == "asleep bound", "somebody else");
        angry.angry_at = sleeper;
        world.open(state);
        require(world.click({7.5, -60, 6.5}) == "awake bound", "the player");
        world.open(state);
        const auto free = world.click({7.5, -60, 6.5}, 1);
        require(free == "asleep bound", "a creative player is " + free);
    }
}

// Where a dead player returns with a bed or an anchor whose first place holds
// the block or stands on it (probe travel/bedside).
CIRCUIT_TEST("a player returns beside a bed or an anchor to the place that the official servers choose") {
    constexpr auto nether = DimensionId::the_nether;
    for (const std::string version : {"1.21.4", "1.21.8"}) {
        int compared = 0;
        std::string wrong;
        recorded::each("travel/bedside", version, [&](const std::string& name, const Json& value) {
            std::istringstream words(name);
            std::string word, text;
            words >> word;
            const bool anchor = word == "anchor";
            if (anchor) words >> word;
            words >> text;
            if (anchor && word == "in" && text == "cactus") text = "air"; // it broke, as beside the bed
            BlockPos at{16, anchor ? 100 : -60, 7};
            const bool forced = word == "forced"; // no bed, only the cells of the body
            std::string floor = "stone";
            if (forced) {
                at.z = 8;
                std::string skip;
                int up{};
                if (text == "over") words >> floor, text = "light";
                else words >> skip >> up;
                at.y += up;
            } else if (word == "on") at.y -= 1;
            else if (word == "below") {
                std::string skip;
                int up{};
                words >> skip >> up;
                at.y += up;
            } else if (word != "in") return;
            const auto& body = anchor || forced || word == "below" ? value : value.items().front();
            if (&body != &value && !value.items().at(1).items().front().as_string().starts_with("Test passed")) return; // it broke
            const auto level = anchor ? nether : DimensionId::overworld;
            Bedroom world(version);
            if (text == "cactus" && forced) return; // it breaks on this ground
            world.step({CommandBody{ticket(5, {1, 0}, 3)}}, level);
            std::vector<CommandBody> room;
            const BlockPos home{16, anchor ? 100 : -60, 8};
            for (int x = 10; x <= 22; ++x)
                for (int z = 2; z <= 14; ++z) room.push_back(place({x, home.y - 1, z}, blocks::stone()));
            if (forced) room.push_back(place({16, -61, 8}, recorded::block(floor)));
            else if (anchor) room.push_back(place(home, recorded::block("respawn_anchor[charges=4]")));
            else room.push_back(place({15, -60, 8}, Bedroom::half("foot"))), room.push_back(place(home, Bedroom::half("head")));
            // No command sets a moving piston: a real one pushes stone into the cell.
            const bool moving = text == "moving_piston";
            if (moving) {
                room.push_back(place({at.x - 2, at.y, at.z}, blocks::piston(Direction::east)));
                room.push_back(place({at.x - 1, at.y, at.z}, blocks::stone()));
            } else room.push_back(place(at, recorded::block(text)));
            world.step(std::move(room), level);
            world.step({PlayerPresence{sleeper, {2.5, -60, 2.5}}, PlayerMode{sleeper, 0}});
            world.step({PlayerHurt{sleeper, 1000, static_cast<std::uint8_t>(circuit::gameplay::Harm::kill)}});
            auto state = world.strict->dump();
            state.players.front().avatar->respawn = circuit::gameplay::RespawnPoint{level, home, 90, true};
            world.open(state);
            if (moving) {
                world.step({place({at.x - 2, at.y, at.z - 1}, blocks::redstone_block())});
                require(world.strict->block(level, at)->is(BlockType::moving_piston), "the piston moves");
            }
            world.step({PlayerRespawn{sleeper, {2.5, -60, 2.5}}}, level);
            const auto back = world.strict->dump().players.front().avatar.value();
            const auto here = back.dimension == level ? std::format("{} {} {}", back.position.x, back.position.y, back.position.z) : "the world spawn";
            const auto& pos = recorded::at(body, "Pos").items();
            auto expected = std::format("{} {} {}", pos.at(0).as_number(), pos.at(1).as_number(), pos.at(2).as_number());
            if (forced) {
                // A portal takes the player on, and the ground of the world spawn is drawn.
                const auto point = std::format("{} {} {}", 16.5, -60 + .1, 8.5);
                const bool there = (pos.at(0).as_number() == 16.5 && pos.at(2).as_number() == 8.5) ||
                                   recorded::at(body, "Dimension").as_string() == "minecraft:the_end";
                if (there != (here == point)) wrong += std::format("\n  {} {}: {}, recorded {}", version, name, here, expected);
                ++compared;
                return;
            }
            // The End portal in the chosen cell has taken the recorded player on.
            if (level != nether && recorded::at(body, "Dimension").as_string() == "minecraft:the_end")
                expected = std::format("{} {} {}", at.x + .5, at.y, at.z + .5);
            ++compared;
            if (here != expected) wrong += std::format("\n  {} {}: {}, recorded {}", version, name, here, expected);
        });
        require(wrong.empty(), wrong);
        require(compared > 140, std::format("{} cases", compared));
    }
}
} // namespace
