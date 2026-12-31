// SPDX-License-Identifier: AGPL-3.0-only
#include "command_exchange.hpp"
#include "../sim/species_scene.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/gameplay/actor_items.hpp>
#include <circuit/gameplay/decorated_pot.hpp>
#include <circuit/storage/world_directory.hpp>

namespace circuit::test::exchange {
namespace {
constexpr auto level = DimensionId::overworld;

StoredPlacement mine(BlockPos pos, Vec3 destination) {
    StoredPlacement command{};
    command.from = command.to = {52, 64, 8};
    command.return_only = true;
    auto& grant = command.loot.emplace();
    grant.mode = LootGrant::Mode::spawn;
    grant.destination = destination;
    grant.mine = LootGrant::Mine{pos, {items::diamond_pickaxe, 1}};
    return command;
}

StoredPlacement replace(const Entity& entity, std::string table) {
    StoredPlacement command{};
    command.from = command.to = {52, 64, 8};
    command.return_only = true;
    auto& grant = command.loot.emplace();
    grant.mode = LootGrant::Mode::replace_entity;
    grant.tables.push_back(std::move(table));
    auto& slots = grant.slots.emplace();
    slots.first = 98;
    slots.targets.push_back({entity.id, entity.uuid.high, entity.uuid.low, level});
    return command;
}

CIRCUIT_TEST("loot sources replay from a saved world with the same equipment, components and draws") {
    constexpr BlockPos box{49, 64, 3}, chest{51, 64, 3}, sealed{53, 64, 3}, pot{55, 64, 3};
    constexpr PotSides faces{items::angler_pottery_sherd, items::archer_pottery_sherd, items::brick, items::blade_pottery_sherd};
    for (bool modern : {false, true}) {
        const auto data = content(modern);
        if (!data) continue;
        const auto* id = modern ? "java-1.21.8" : "java-1.21.4";
        species::Scene scene(id, 0);
        scene.options.data = data->game;
        scene.open(scene.strict->dump());
        const auto clay = registry::find_block(scene.bundle.schema.content_release, "decorated_pot").value();
        auto before = scene.step({place(box, blocks::shulker_box(Direction::up)), place(chest, blocks::chest(Direction::north)),
                                  place(sealed, blocks::shulker_box(Direction::up)),
                                  place(pot, BlockState::registered(registry::block(clay).default_state))});
        const auto label = named(items::chest, 1, "Named", 0, scene.bundle.protocol).components;
        const DeferredLoot hidden{DeferredLoot::Table::named, 5, "minecraft:chests/igloo_chest"};
        for (auto& [pos, be] : before.level(level).block_entities) {
            if (pos == sealed) be.loot = hidden;
            if (pos == pot) {
                be.pot_sherds = faces;
                be.slots[0] = {items::brick, 3};
            }
            if (pos == box || pos == chest) {
                be.components = label;
                be.slots[0] = {items::stick, 2};
                be.slots[3] = {items::apple, 5};
            }
        }
        const auto& zombie = species::put(before, EntityKind::zombie, {52.5, 64, 6.5}, 4411, true);
        const auto target = zombie.id;
        auto weapon = replace(zombie, "minecraft:gameplay/sniffer_digging");
        scene.open(before);
        const TickInput input{before.time + 1, scene.admit({mine(box, {49.5, 66, 8.5}), mine(chest, {51.5, 66, 8.5}),
                                                          mine(sealed, {53.5, 66, 8.5}), weapon, mine(pot, {55.5, 66, 8.5})})};
        MemoryFilesystem files;
        {
            storage::WorldDirectory writer(files, "loot", id, std::string(portal_rules), before.entity_namespace);
            writer.checkpoint({id, std::string(portal_rules), 41, before, {}}).value();
            writer.append(input, true).value();
        }
        scene.strict->advance(input.commands);
        auto disk = files.crashed();
        storage::WorldDirectory reader(disk, "loot", id, std::string(portal_rules), before.entity_namespace);
        const auto saved = reader.recover().value().value();
        require(saved.inputs == std::vector{input}, "the log has the request, including the selected identity");
        scene.oracle = oracle::oracle_engine_factory()(scene.bundle, 41, scene.options, &saved.checkpoint.state);
        scene.oracle->advance(saved.inputs.front().commands);
        const auto state = scene.strict->dump();
        const auto receipts = scene.strict->placement_updates();
        const auto image = [&](const WorldDump& world) {
            return storage::encode_checkpoint({id, std::string(portal_rules), 41, world, {}});
        };
        require(receipts.size() == 5 && std::ranges::equal(receipts, scene.oracle->placement_updates()) &&
                scene.strict->trace() == scene.oracle->trace() && scene.strict->changes() == scene.oracle->changes() &&
                scene.strict->events() == scene.oracle->events() && scene.strict->persistence() == scene.oracle->persistence() &&
                state == scene.oracle->dump() && image(state) == image(scene.oracle->dump()), "strict live and oracle after recovery");
        // kept_data: the chest copies only its name, the shulker also copies
        // its sparse contents and the sealed shulker keeps its loot id and seed.
        const auto contents = block_entity_at(before, box)->slots;
        require(receipts[0].result.single == ItemStack{items::shulker_box, 1, 0, data->game->with_container(label, contents).value()},
                "filled shulker box");
        require(receipts[1].result.single == ItemStack{items::chest, 1, 0, label}, "named chest");
        const auto& copy = receipts[2].result.single;
        require(copy.item == items::shulker_box && copy.count == 1 && copy.components.added().size() == 1, "sealed copy");
        const auto* codec = protocol::ComponentCodec::for_protocol(scene.bundle.schema.component_schema);
        const auto& part = copy.components.added().front();
        const auto seal = codec->to_save(part.type, part.value, data->components).value();
        require(part.type == codec->type_id("container_loot") && seal.find("loot_table") &&
                seal.find("loot_table")->text() == hidden.id() && seal.find("seed") && seal.find("seed")->integer() == 5,
                "the recorded seal");
        require(block_entity_at(state, sealed)->loot == hidden && block_entity_at(state, chest)->slots == contents &&
                block_entity_at(state, box)->slots == contents && count_items(state, items::apple) == 10, "no removal or spill");
        const auto equipped = actor_item(*entity_in(state, target), 98);
        require(equipped && !equipped->empty() && *equipped == receipts[3].result.single, "reply names the equipped item");
        require(receipts[4].result.single == ItemStack{items::decorated_pot, 1, 0, data->game->pot_decorations(faces).value()} &&
                block_entity_at(state, pot)->slots[0] == ItemStack{items::brick, 3} && count_items(state, items::brick) == 3,
                "the intact decorated pot keeps the recorded sides without spilling its bricks");
        scene.save(state);
        auto denied = weapon;
        denied.return_only = false;
        denied.stores = {{false, std::vector<ScoreKey>{{"loot", "absent"}}}};
        const auto blocked = scene.step({denied});
        require(scene.strict->placement_updates().front().result.status == PlacementStatus::capacity &&
                actor_item(*entity_in(blocked, target), 98) == equipped && blocked.overworld().sequences == state.overworld().sequences,
                "a missing score objective commits no equipment or random cursor");
        auto& slots = *weapon.loot->slots;
        slots.targets.front().low ^= 128;
        const auto refused = scene.step({weapon});
        require(actor_item(*entity_in(refused, target), 98) == equipped &&
                refused.overworld().sequences == state.overworld().sequences &&
                scene.strict->placement_updates().front().result.status == PlacementStatus::unchanged,
                "a stale target commits no equipment or random cursor");
    }
}

CIRCUIT_TEST("loot mine reads recorded stack counts and stores the command result in a positioned frame") {
    for (bool modern : {false, true}) {
        const auto data = content(modern);
        if (!data) continue;
        const std::string version = modern ? "1.21.8" : "1.21.4";
        Server host(("java-" + version).c_str(), data, ranks());
        std::ifstream recorded(CIRCUIT_SOURCE_DIR "/tests/fixtures/probes/loot/kept_data-" + version + ".jsonl");
        std::map<std::string, std::vector<ItemStack>> rows;
        for (std::string line; std::getline(recorded, line);) {
            const auto row = auth::Json::parse(line).value();
            const auto* name = row.string("case");
            if (!name || !name->ends_with(", loot mine")) continue;
            auto& stacks = rows[*name];
            for (const auto& stack : row.find("value")->find("stacks")->items())
                stacks.push_back({items::by_name(*stack.string("id")).value(),
                                  static_cast<std::uint8_t>(stack.find("count")->as_number())});
        }
        (void)host.command("scoreboard objectives add results dummy");
        for (auto [name, block] : {std::pair{"flower pot", "potted_poppy"}, {"candles", "candle[candles=3]"},
                                  {"chiseled bookshelf", "chiseled_bookshelf"}, {"spawner", "spawner"}, {"vault", "vault"},
                                  {"suspicious sand", "suspicious_sand"}, {"empty shulker box", "red_shulker_box"},
                                  {"banner", "red_banner"}, {"head", "player_head"}, {"enchanting table", "enchanting_table"},
                                  {"pot", "decorated_pot"}, {"turtle eggs", "turtle_egg[eggs=3]"},
                                  {"daylight detector", "daylight_detector[inverted=true]"},
                                  {"respawn anchor", "respawn_anchor[charges=2]"},
                                  {"bee_nest with honey 5", "bee_nest[honey_level=5]"},
                                  {"beehive with honey 0", "beehive[honey_level=0]"}}) {
            const auto& stacks = rows.at(std::string(name) + ", loot mine");
            const auto placed = host.command("setblock 0 -60 2 " + std::string(block));
            if (placed.size() != 1 || !placed.front().contains("commands.setblock.success")) {
                note_fault(std::string(name) + (placed.empty() ? " missing block" : " " + placed.front()), version);
                continue;
            }
            const auto prior = host.engine->dump();
            const auto reply = host.command("execute positioned 0 -60 2 store result score r results store success score s results "
                                            "run loot spawn 0 -58 0 mine ~ ~ ~ diamond_pickaxe");
            const std::string report = std::string(name) + (reply.empty() ? " (silent)" : " " + reply.front());
            if (reply.size() != 1 || !reply.front().contains("commands.drop.success.") ||
                host.score("r", "results") != static_cast<int>(stacks.size()) || host.score("s", "results") != 1)
                note_fault("stores for " + report, version);
            const auto after = host.engine->dump();
            std::vector<ItemStack> dropped;
            for (const auto& e : after.overworld().entities)
                if (e.kind == EntityKind::item && e.id.value >= prior.next_entity_id) dropped.push_back(e.item().stack);
            if (dropped != stacks || state_at(prior, {0, -60, 2}) != state_at(after, {0, -60, 2})) note_fault(report, version);
        }
        (void)host.command("setblock 0 -60 2 candle[candles=3]");
        const auto direct = host.command("loot spawn 0 -58 0 mine 0 -60 2 diamond_pickaxe");
        require(direct.size() == 1 && direct.front().contains("commands.drop.success.single") &&
                direct.front().contains("minecraft:candle"), direct.empty() ? "missing mine reply" : direct.front());
        (void)host.command("summon zombie 3 -60 3 {NoAI:1b,Tags:[\"z\"],PersistenceRequired:1b}");
        const auto reply = host.command("execute store result score r results store success score s results run "
                                        "loot replace entity @e[tag=z] weapon loot minecraft:blocks/dirt");
        require(host.score("r", "results") == 1 && host.score("s", "results") == 1 &&
                reply.size() == 1 && reply.front().contains("commands.drop.success.single") &&
                reply.front().contains("minecraft:dirt"), reply.empty() ? "no replacement reply" : reply.front());
        (void)host.command("summon chest_minecart 9 -60 9 {Tags:[\"c\"]}");
        (void)host.command("item replace entity @e[tag=c] container.0 with dirt 5");
        const auto cart = host.command("execute store result score r results store success score s results run "
                                       "loot replace entity @e[tag=c] container.0 5 loot minecraft:blocks/stone");
        require(host.score("r", "results") == 5 && host.score("s", "results") == 1 &&
                cart.size() == 1 && cart.front().contains("commands.drop.success.multiple"),
                cart.empty() ? "no cart reply" : cart.front());
        const auto guest = host.other("op1");
        const auto first = host.engine->dump().next_entity_id;
        host.network.receive(guest, host.play("chat_command").string("loot spawn 0 -58 0 mine 0 -60 2 diamond_pickaxe", 32767).take());
        host.tick(2);
        require(host.engine->dump().next_entity_id == first, "level one cannot create loot");
    }
}
} // namespace
} // namespace circuit::test::exchange
