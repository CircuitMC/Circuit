// SPDX-License-Identifier: AGPL-3.0-only
#include "../../app/world.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <algorithm>
#include <cstdlib>
#include <filesystem>

namespace {
using namespace circuit;
using namespace circuit::test;
using app::World;
constexpr PlayerKey reader{81, 23};
constexpr PlayerKey guest{8, 7};
constexpr std::uint32_t next_ticket = 1060;

struct RecipeWorld {
    std::filesystem::path path;
    RecipeWorld() {
        auto name = (std::filesystem::temp_directory_path() / "circuit-recipes-XXXXXX").string();
        require(::mkdtemp(name.data()), "temporary recipe world");
        path = name;
    }
    ~RecipeWorld() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
};

app::Config rulebook(const char* version) {
    auto config = app::parse_config("floor-y=-61\nseed=41\nlog-sync-ticks=20\ngame-rule.spawnChunkRadius=0\n"
                                   "player-rules=v15\nentity-namespace=cccd163e-d395-4b9b-a4c8-046d64a75065\n");
    config.version = version;
    return config;
}

server::ServerData recipe_data(const app::Config& config) {
    auto data = server::load_server_data(config.bundle(), {}).value();
    auto rules = std::make_shared<gameplay::GameData>();
    rules->crafting.resize(4);
    data.game = std::move(rules);
    return data;
}

void readers(World& world) {
    world.commands().admit(ticket(1030, {}, 0)).value();
    world.advance();
    for (auto who : {reader, guest}) {
        world.commands().admit(PlayerPresence{who, {.5, -60, .5}}).value();
        world.commands().admit(PlayerMode{who, 0}).value();
    }
    world.commands().admit(KnowRecipes{reader, {3}}).value();
    world.advance();
}

CIRCUIT_TEST("frozen recipe grants preserve group order, repeated knowledge and two cold reopens") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto config = rulebook(version);
        const auto data = recipe_data(config);
        const auto award = [](World& world) {
            auto& queue = world.commands();
            queue.admit(KnowRecipes{reader, {2, 3, 2}}).value();
            queue.admit(KnowRecipes{guest, {0}}).value();
            queue.admit(KnowRecipes{reader, {1, 2}}).value();
        };
        const auto repeat = [](World& world) {
            world.commands().admit(KnowRecipes{reader, {3}}).value();
            world.commands().admit(PlayerFrozenTick{reader}).value();
        };
        World whole(config, data, World::Open::play);
        readers(whole);
        award(whole);
        repeat(whole);
        whole.advance();
        for (bool close : {false, true}) {
            RecipeWorld location;
            auto disk = config;
            disk.world = location.path;
            {
                World world(disk, data, World::Open::play);
                readers(world);
                world.save(next_ticket);
                award(world);
                require(world.can_tick_frozen_players(), "grants cannot block the player clock");
                const auto first = world.apply_frozen(next_ticket);
                require(first && first->admitted.size() == 3 &&
                        first->receipt.recipe_grants == runtime::RecipeGrants{{reader, {1, 2, 3}}, {guest, {0}}} &&
                        first->receipt.frozen_players.empty() && first->receipt.slots.empty(),
                        "recipe-only receipt exposes no unrelated inventory");
                repeat(world);
                const auto next = world.apply_frozen(next_ticket);
                require(next && next->receipt.first_root == 3 &&
                        next->receipt.recipe_grants == runtime::RecipeGrants{{reader, {3}}} &&
                        next->receipt.frozen_players.at(reader).known_crafting == std::vector<std::uint32_t>{1, 2, 3} &&
                        world.read_engine().player(reader)->known_crafting == std::vector<std::uint32_t>{3},
                        "repeated known recipe and player update share the same open tick");
                if (close) {
                    world.advance();
                    require(world.engine().dump() == whole.engine().dump() && world.engine().events() == whole.engine().events(),
                            "one advance preserves the ordinary result and event order");
                }
            }
            for (int count = 0; count < 2; ++count) {
                World restored(disk, data, World::Open::existing);
                require(!restored.has_open_tick() && restored.engine().dump() == whole.engine().dump() &&
                        restored.commands().next_admission() == whole.commands().next_admission(),
                        "recovery applies an unfinished or closed tick exactly once");
            }
        }
    }
}

CIRCUIT_TEST("frozen recipe grants defer unsupported operations and never overtake an earlier click") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto config = rulebook(version);
        const auto data = recipe_data(config);
        const auto deferred = [&](CommandBody body, const server::ServerData& profile) {
            World world(config, profile, World::Open::play);
            readers(world);
            world.commands().admit(std::move(body)).value();
            world.commands().admit(KnowRecipes{reader, {1}}).value();
            require(!world.can_tick_frozen_players() && !world.apply_frozen(next_ticket) && !world.has_open_tick() &&
                    !world.can_tick_frozen_players() && world.pending_commands() == 2 &&
                    world.read_engine().player(reader)->known_crafting == std::vector<std::uint32_t>{3},
                    "ordinary recipe semantics wait for the entire pending group");
            world.advance();
            require(std::ranges::contains(world.engine().player(reader)->known_crafting, 1u),
                    "the later grant remains available on the normal world step");
        };
        deferred(KnowRecipes{reader, {}}, data);
        deferred(KnowRecipes{reader, {3}, false}, data);
        deferred(KnowRecipes{reader, {1}, true, true}, data);
        deferred(KnowRecipes{reader, {4}}, data);
        deferred(KnowRecipes{{123, 456}, {0}}, data);
        deferred(KnowRecipes{reader, {2}}, server::load_server_data(config.bundle(), {}).value());
        ContainerClick click{};
        click.player = reader;
        deferred(click, data);
        auto old = config;
        old.set("player-rules", "true");
        const auto classic = recipe_data(old);
        World legacy(old, classic, World::Open::play);
        readers(legacy);
        legacy.commands().admit(KnowRecipes{reader, {2}}).value();
        require(!legacy.apply_frozen(next_ticket) && legacy.pending_commands() == 1 && !legacy.has_open_tick(),
                "earlier profiles still wait for a world step");
    }
}
} // namespace
