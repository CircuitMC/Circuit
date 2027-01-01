// SPDX-License-Identifier: AGPL-3.0-only
// Every block item of both versions put down by a player, saved, loaded and
// broken again, under the newest rules on the runtime and the oracle.
#include "../oracle/oracle_engine.hpp"
#include "../storage/format_records.hpp"
#include "../support/placement_scenes.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/server_data.hpp"
#include "../../src/server/wire.hpp"
#include "../../src/storage/columns.hpp"
#include "../../src/view/data_command.hpp"
#include "column_fixture.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/server/anvil.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/nbt.hpp>
#include <format>
#include <iostream>
#include <map>
#include <set>

namespace {
using namespace circuit::test;
namespace anvil = circuit::server::anvil;
namespace server = circuit::server;
namespace runtime = circuit::runtime;
namespace storage = circuit::storage;
constexpr auto surface = DimensionId::overworld;
constexpr circuit::entity::Uuid space{41, 17};
constexpr PlayerKey alice{1, 2};

struct Pair {
    const VersionBundle& bundle;
    std::unique_ptr<runtime::Engine> strict, oracle;
    Admissions admit;

    void open(const WorldDump& state, const runtime::EngineOptions& options = {}) {
        strict = runtime::strict_engine_factory()(bundle, 7, options, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, options, &state);
        require(strict->dump() == state && oracle->dump() == state, "loading keeps the world");
    }
    void advance(std::vector<CommandBody> bodies = {}) {
        const auto batch = admit(std::move(bodies));
        strict->advance(batch);
        oracle->advance(batch);
    }
    WorldDump state() const {
        auto out = strict->dump();
        require(out == oracle->dump(), "the runtime's world is the oracle's");
        return out;
    }
};

constexpr BlockPos floor_cell{2, 1, 3}, target{2, 2, 3};

void step(Pair& world, std::vector<CommandBody> commands) {
    world.advance(std::move(commands));
    require(world.strict->trace() == world.oracle->trace() && world.strict->changes() == world.oracle->changes() &&
            world.strict->events() == world.oracle->events() && world.strict->persistence() == world.oracle->persistence(),
            "placed item trace, changes, events and persistence");
    (void)world.state();
}

void place_item(Pair& world, const runtime::EngineOptions& options, const ItemStack& stack, Direction face = Direction::up) {
    WorldDump start;
    start.entity_namespace = space;
    start.next_entity_id = 1;
    world.open(start, options);
    step(world, {ticket(1, {}, 0)});
    const auto support = target.relative(opposite(face));
    step(world, {place(support, blocks::stone()), place({1, 1, 3}, blocks::stone()),
                 PlayerPresence{alice, {1.5, 2, 3.5}}, PlayerMode{alice, 0}});
    step(world, {SetPlayerSlot{alice, hotbar_first, stack},
                 PlayerUse{alice, hotbar_first, support, face, Direction::north, Direction::north, false, true, 3, 3}});
    require(world.strict->player(alice)->slots[hotbar_first].empty(), "placed the item");
}

column_fixture::Tag reload_block(Pair& world, const runtime::EngineOptions& options, const ComponentPatch& kept) {
    const auto& bundle = world.bundle;
    const storage::Checkpoint saved{std::string(bundle.id), std::string(portal_rules), 7, world.state(), {}};
    const auto restored = storage::decode_checkpoint(storage::encode_checkpoint(saved));
    require(restored && *restored == saved, "placed item checkpoint round trip");
    world.open(restored->state, options);
    const auto* box = block_entity_at(restored->state, target);
    require(box && box->components == kept, "only unapplied components remain");

    // Export the block with its support, independent of the player and tickets.
    WorldDump column;
    column.entity_namespace = space;
    column.next_entity_id = 1;
    auto& level = column.level(surface);
    level.chunks.push_back({.pos = {0, 0}});
    level.blocks.emplace_back(floor_cell, blocks::stone().raw());
    level.blocks.emplace_back(target, state_at(restored->state, target).raw());
    level.next_block_entity_order = box->order + 1;
    level.block_entities.emplace_back(target, *box);
    const auto bytes = storage::detail::encode_column(level, storage::detail::player_format);
    require(storage::detail::decode_column(bytes, {surface, chunk_of(target)}, storage::detail::player_format) ==
            column_payload(level), "native column keeps the block and its components");
    column_fixture::Directory dir;
    const auto path = dir.root / "world";
    const auto out = anvil::export_world(column, bundle, path, {.expected_entity_namespace = space});
    require(out.has_value(), out ? "" : out.error());
    const auto back = anvil::import_world(path, bundle, {.entity_namespace = space, .read_flat_biome = true});
    require(back && block_entity_at(back->state, target) && *block_entity_at(back->state, target) == *box &&
            state_at(back->state, target) == state_at(column, target), "active block and components survive Anvil");
    world.open(back->state, options);
    step(world, {ticket(1, {}, 0), PlayerPresence{alice, {1.5, 2, 3.5}}});
    step(world, {PlayerMode{alice, 0}});
    return column_fixture::read(path).find("block_entities")->items().at(0);
}

CIRCUIT_TEST("placed items apply chest facing and barrel openness without storing block_state") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        runtime::EngineOptions options;
        options.data = server::load_server_data(bundle, {jar, {}}).value().game;
        const auto type = circuit::protocol::ComponentCodec::for_protocol(bundle.protocol)->type_id("block_state").value();
        for (const auto kind : {items::chest, items::barrel}) {
            Pair world{bundle, {}, {}, {}};
            const bool chest = kind == items::chest;
            const auto property = circuit::protocol::Writer{}.varint(1).string(chest ? "facing" : "open").string(chest ? "east" : "true").take();
            const auto name = named(kind, 1, "Hoard", 0, bundle.protocol);
            const auto patch = ComponentPatch::make(bundle.protocol, {name.components.added().front(), {type, property}}, {}, {});
            place_item(world, options, {kind, 1, 0, patch});
            const auto placed = state_at(world.state(), target);
            require(chest ? placed.facing() == Direction::east : placed.flag(), "the property changes the block");
            const auto row = reload_block(world, options, name.components);
            require(row.find("CustomName") && (!row.find("components") || row.find("components")->keys().empty()),
                    "no second copy of the applied property in Anvil");
            step(world, {PlayerBreak{alice, target, true}});
            const auto broken = world.state();
            require(count_items(broken, kind) == 1 && broken.overworld().entities.front().saved_stack() == name,
                    "the dropped container has just its name");
        }
    }
}

CIRCUIT_TEST("placed items keep names and custom data beside live block records through both saves") {
    using column_fixture::Tag;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = server::load_server_data(bundle, {jar, {}}).value();
        runtime::EngineOptions options;
        options.data = data.game;
        const server::Wire wire(bundle.protocol, data.components);
        const auto& tables = *circuit::protocol::ContentTables::for_protocol(bundle.protocol);
        // clicking_keepsakes: both fields are components, including the name.
        const auto check = [](const Tag& root) {
            const auto* fields = root.find("components");
            const auto* name = fields ? fields->find("minecraft:custom_name") : nullptr;
            const auto* custom = fields ? fields->find("minecraft:custom_data") : nullptr;
            require(!root.find("CustomName") && name && *name == Tag::string("\"Hoard\"") &&
                    custom && custom->find("a") && *custom->find("a") == Tag::int_(1) && fields->keys().size() == 2,
                    "recorded custom_name and custom_data");
        };
        for (const auto kind : {"oak_sign", "conduit", "sculk_sensor", "calibrated_sculk_sensor",
                                "beehive", "bee_nest", "suspicious_sand", "suspicious_gravel"}) {
            Pair world{bundle, {}, {}, {}};
            const auto item = std::string(kind) + R"([custom_name='"Hoard"',custom_data={a:1}])";
            const auto stack = server::item_argument(item, tables, wire.components(), data.components).value().stack;
            place_item(world, options, stack);
            if (stack.item == items::oak_sign)
                step(world, {PlayerSignUpdate{alice, target, true, {"a", "", "", ""}}});
            const auto placed = world.state();
            const auto* box = block_entity_at(placed, target);
            require(box && box->bound_inventory() && box->components == stack.components, item);
            if (box->sign) require(box->sign->front.lines[0] == "a", "sign stays editable");
            const auto seen = circuit::view::block_data_source(*box, state_at(placed, target), target, tables, wire);
            require(seen.has_value(), "can inspect the placed block");
            check(*seen);
            check(reload_block(world, options, stack.components));
            step(world, {SetPlayerSlot{alice, hotbar_first, {items::netherite_pickaxe, 1}}, PlayerBreak{alice, target, true}});
            const auto broken = world.state();
            require(state_at(broken, target).is_air() && !block_entity_at(broken, target), "the block and record are gone");
            if (stack.item == items::suspicious_gravel || stack.item == items::calibrated_sculk_sensor) continue;
            std::vector<ItemStack> drops;
            for (const auto& entity : broken.overworld().entities)
                if (entity.kind == EntityKind::item) drops.push_back(entity.saved_stack());
            const bool plain = box->sign || box->conduit || stack.item == items::beehive;
            require(plain ? drops == std::vector<ItemStack>{{stack.item, 1}} : drops.empty(), "ordinary mining of " + item);
        }
    }
}

CIRCUIT_TEST("placed heads and enchanting tables recover their name and custom data after Anvil import") {
    using column_fixture::Tag;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = server::load_server_data(bundle, {jar, {}}).value();
        runtime::EngineOptions options;
        options.data = data.game;
        const auto& tables = *circuit::protocol::ContentTables::for_protocol(bundle.protocol);
        const auto& codec = *circuit::protocol::ComponentCodec::for_protocol(bundle.protocol);
        const auto item = [&](const std::string& text) {
            return server::item_argument(text, tables, codec, data.components).value().stack;
        };
        for (const auto kind : {"skeleton_skull", "player_head", "enchanting_table"}) {
            Pair world{bundle, {}, {}, {}};
            const auto stack = item(std::string(kind) + R"([custom_name='"Hoard"',custom_data={a:1}])");
            place_item(world, options, stack);
            auto row = reload_block(world, options, stack.components);
            const bool table = stack.item == items::enchanting_table;
            const auto* name = row.find(table ? "CustomName" : "custom_name");
            const auto* fields = row.find("components");
            require(name && *name == Tag::string("\"Hoard\"") && fields && fields->keys().size() == 1 &&
                    fields->find("minecraft:custom_data"), "separate name and component map as in clicking_keepsakes");

            const auto state = state_at(world.state(), target);
            row.set("extension", Tag::int_(37));
            const auto opaque = anvil::read_block_data(bundle, data.components, state, row);
            require(opaque && opaque->components.empty() && !opaque->saved.empty(), "extended data remains opaque");
            const auto again = anvil::write_block_data(bundle, data.components, state, *opaque);
            require(again && again->find("extension") && *again->find("extension") == Tag::int_(37), "extension retained");

            if (!table) continue;
            step(world, {SetPlayerSlot{alice, hotbar_first, {items::netherite_pickaxe, 1}}, PlayerBreak{alice, target, true}});
            const auto broken = world.state();
            require(broken.overworld().entities.size() == 1 &&
                    broken.overworld().entities.front().saved_stack() == item(R"(enchanting_table[custom_name='"Hoard"'])"),
                    "mining the imported table returns its name");
        }
    }
}

CIRCUIT_TEST("mining a reloaded head returns the recorded player profile, sound and name") {
    using column_fixture::Tag;
    for (const std::string version : {"1.21.4", "1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay("java-" + version, portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = server::load_server_data(bundle, {jar, {}}).value();
        runtime::EngineOptions options;
        options.data = data.game;
        std::map<std::string, std::string> cases{
            {"head with a profile, pickaxe", "player_head"},
            {"wall head with a profile, pickaxe", "player_wall_head[facing=north]"},
            {"named head, pickaxe", "player_head"},
            {"creeper head with a sound, pickaxe", "creeper_head"},
            {"named enchanting table, pickaxe", "enchanting_table"}};
        std::ifstream file(CIRCUIT_SOURCE_DIR "/tests/fixtures/probes/loot/kept_data-" + version + ".jsonl");
        for (std::string line; std::getline(file, line);) {
            const auto row = circuit::auth::Json::parse(line).value();
            const auto* scene = row.string("case");
            if (!scene || !cases.contains(*scene)) continue;
            const auto state = scenes::state_of(version, cases.at(*scene));
            const auto& value = *row.find("value");
            auto before = server::storage_literal(value.find("before")->items().at(0).as_string(), bundle.protocol == 772).value();
            const auto box = anvil::read_block_data(bundle, data.components, state, before);
            require(box && !box->components.empty() && box->saved.empty(), *scene);
            const auto& drops = value.find("stacks")->items();
            require(drops.size() == 1 && drops.front().string("id"), *scene);
            ItemStack item{items::by_name(*drops.front().string("id")).value(), 1, 0, box->components};
            Pair world{bundle, {}, {}, {}};
            place_item(world, options, item, scene->starts_with("wall") ? Direction::north : Direction::up);
            require(state_at(world.state(), target) == state, *scene);
            const auto saved = reload_block(world, options, item.components);
            before.set("x", Tag::int_(target.x));
            before.set("y", Tag::int_(target.y));
            before.set("z", Tag::int_(target.z));
            require(circuit::protocol::nbt::canonical(saved) == circuit::protocol::nbt::canonical(before), *scene);
            step(world, {SetPlayerSlot{alice, hotbar_first, {items::diamond_pickaxe, 1}}, PlayerBreak{alice, target, true}});
            const auto broken = world.state();
            // The creeper head leaves its sound behind. The other drops keep every field.
            if (!drops.front().find("components")) item.components = {};
            require(broken.overworld().entities.size() == 1 && broken.overworld().entities.front().saved_stack() == item, *scene);
            cases.erase(*scene);
        }
        require(cases.empty(), version + " kept_data");
    }
}

CIRCUIT_TEST("placed items keep live hive residents separate from item components on a silk touch break") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = server::load_server_data(bundle, {jar, {}}).value();
        runtime::EngineOptions options;
        options.data = data.game;
        const auto& tables = *circuit::protocol::ContentTables::for_protocol(bundle.protocol);
        const auto& codec = *circuit::protocol::ComponentCodec::for_protocol(bundle.protocol);
        const auto tool = server::item_argument(bundle.protocol == 772 ? "diamond_pickaxe[enchantments={silk_touch:1}]"
            : "diamond_pickaxe[enchantments={levels:{silk_touch:1}}]", tables, codec, data.components).value().stack;
        for (const auto kind : {items::beehive, items::bee_nest}) {
            Pair world{bundle, {}, {}, {}};
            apiary::Hive hive;
            hive.bees.emplace_back().ticks = 5;
            const auto patch = data.game->hive_components(hive, 5).value();
            place_item(world, options, {kind, 1, 0, patch});
            const auto row = reload_block(world, options, {});
            require(row.find("bees") && row.find("bees")->items().size() == 1 &&
                    (!row.find("components") || row.find("components")->keys().empty()), "one live list and no stale copy");
            const auto before = world.state();
            const auto* box = block_entity_at(before, target);
            require(box && box->hive && box->hive->bees.size() == 1 && box->hive->bees.front().ticks > 5,
                    "the bee's clock runs after a reload");
            // kept_data: Silk Touch takes the current resident and honey level.
            const auto current = data.game->hive_components(*box->hive, 5).value();
            step(world, {SetPlayerSlot{alice, hotbar_first, tool}, PlayerBreak{alice, target, true}});
            const auto broken = world.state();
            require(broken.overworld().entities.size() == 1 &&
                    broken.overworld().entities.front().saved_stack() == ItemStack{kind, 1, 0, current},
                    "one hive item with the current clock and honey");

            const auto name = named(kind, 1, "Hoard", 0, bundle.protocol).components;
            const auto mixed = data.game->with_component_from(patch, name, "custom_name").value();
            place_item(world, options, {kind, 1, 0, mixed});
            const auto named_hive = reload_block(world, options, name);
            require(named_hive.find("bees") && named_hive.find("bees")->items().size() == 1 &&
                    named_hive.find("components") && named_hive.find("components")->find("minecraft:custom_name"),
                    "the name belongs to the hive beside the live resident");
        }
    }
}

struct Site {
    std::string item;
    BlockPos target;
    BlockState placed{blocks::air()};
};

// The items of the official report, and whether any of its contexts placed
// one, without those that the release lacks.
std::map<std::string, bool> reported(std::string_view release) {
    const auto lines = [](const char* file) {
        std::ifstream in(std::filesystem::path(CIRCUIT_SOURCE_DIR) / "tests/fixtures/placement" / file);
        require(in.is_open(), file);
        std::vector<std::vector<std::string>> out;
        for (std::string line; std::getline(in, line);)
            if (!line.empty() && line.front() != '#') out.push_back(scenes::split(line, ' '));
        return out;
    };
    std::map<std::string, bool> out;
    for (const auto& f : lines("placement-1.21.8.txt"))
        out[f[0].substr(10)] = std::ranges::any_of(f | std::views::drop(1), [](const auto& s) { return s != "none" && s != "\""; });
    if (release != "1.21.8")
        for (const auto& f : lines("placement-1.21.4-only.txt"))
            if (f[0] == "absent")
                for (const auto& item : f | std::views::drop(1)) out.erase(item.substr(10));
    return out;
}

// The block of an item: its name without "wall_", or what a scene recorded.
std::string kind_of(std::string notation) {
    notation = notation.substr(0, notation.find('['));
    if (notation.starts_with("minecraft:")) notation.erase(0, 10);
    if (const auto wall = notation.find("wall_"); wall != std::string::npos) notation.erase(wall, 5);
    return notation;
}

scenes::Scene plain(Direction face) {
    scenes::Scene s;
    s.name = "plain";
    s.yaw = 180;
    s.pitch = 10;
    s.face = face;
    s.clicked = BlockPos{}.relative(opposite(face));
    s.cursor = {0.5F, 0.5F, 0.5F};
    s.cells = {{{0, -1, 0}, "grass_block"}};
    if (face != Direction::up) s.cells.push_back({s.clicked, "stone"});
    return s;
}

void round_trip(const char* release) {
    const auto& bundle = **BundleRegistry::select_for_replay(std::string("java-") + release, portal_rules);
    const auto recorded = scenes::read(release);
    const auto report = reported(release);
    WorldDump start;
    start.entity_namespace = space;
    start.next_entity_id = 1;
    Pair world{bundle, {}, {}, {}};
    world.open(start);
    world.advance({ticket(1, {3, 3}, 5), SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0}, PlayerPresence{alice, {0.5, 90, 0.5}}});
    world.advance({PlayerMode{alice, 1}});

    // Each item gets a site of its own: the first recorded scene that takes
    // it, else a click on a floor, a wall or a ceiling, in this order.
    std::vector<Site> sites;
    std::size_t strange = 0;
    std::int32_t next = 0;
    const auto put = [&](const std::string& name, const scenes::Scene& scene, const scenes::Item& item, const std::string& wanted) {
        const BlockPos target{next % 12 * 8 + 4, 80 + next / 144 * 12, next / 12 % 12 * 8 + 4};
        ++next;
        const auto id = items::by_name("minecraft:" + name);
        require(id.has_value(), name);
        auto commands = scenes::build(scene, item, release, target);
        append(commands, scenes::stand(scene, alice, target));
        commands.push_back(SetPlayerSlot{alice, 36, {*id, static_cast<std::uint8_t>(std::min(5, int{items::max_stack(*id)})), 0}});
        for (auto& c : scenes::click(scene, alice, target, true)) {
            if (auto* use = get_if<PlayerUse>(&c)) use->barred = false; // an operator, for the blocks that need one
            commands.push_back(std::move(c));
        }
        world.advance(std::move(commands));
        require(world.strict->player(alice)->slots[36].item == *id, "the player holds " + name);
        const auto now = world.strict->block(surface, target).value();
        if (now.is_air() || now.is(BlockType::water)) return false;
        if (const auto kind = kind_of(scenes::notation_of(now)); kind != wanted) {
            std::cout << std::format("{}: {} became {}, not {}\n", release, name, kind, wanted);
            ++strange;
        }
        sites.push_back({name, target, now});
        return true;
    };
    std::set<std::string> missing;
    for (const auto& [name, item] : recorded.items) {
        const auto taken = std::ranges::find_if(item.outcomes, [](const auto& o) {
            return !o.first.second && o.second && o.second->left == 4 && o.second->cells.starts_with("0 0 0=") && !o.second->cells.contains("=air");
        });
        if (taken == item.outcomes.end()) continue;
        const auto cells = taken->second->cells.substr(6);
        if (!put(name, recorded.scenes.at(taken->first.first), item, kind_of(cells.substr(0, cells.find_first_of(";["))))) missing.insert(name);
    }
    for (const auto& [name, places] : report) {
        if (recorded.items.contains(name)) continue;
        // These items put down a block of another name.
        static const std::map<std::string, std::string> others{{"bamboo", "bamboo_sapling"}, {"glow_berries", "cave_vines"},
            {"powder_snow_bucket", "powder_snow"}, {"redstone", "redstone_wire"}, {"string", "tripwire"}};
        const auto other = others.find(name);
        const auto& block = other == others.end() ? name : other->second;
        if (!put(name, plain(Direction::up), {}, block) && !put(name, plain(Direction::south), {}, block) && !put(name, plain(Direction::down), {}, block) && places)
            missing.insert(name);
    }
    for (const auto& name : missing) std::cout << release << " not placed: " << name << '\n';
    require(!strange, std::format("{} items became other blocks", strange));
    require(missing.empty(), std::format("{} items were not placed", missing.size()));
    for (int i = 0; i < 3; ++i) world.advance();

    // The checkpoint is accepted, holds everything, and the world opens again.
    const auto keep = [&](const char* when) {
        const auto state = world.state();
        const storage::Checkpoint image{std::string(bundle.id), std::string(portal_rules), 7, state, {}};
        const auto restored = storage::decode_checkpoint(storage::encode_checkpoint(image));
        require(restored.has_value(), std::format("{}: the checkpoint is accepted", when));
        require(*restored == image, std::format("{}: the checkpoint holds the world", when));
        world.open(restored->state);
        return state;
    };
    const auto placed = keep("placed");
    for (const auto& site : sites)
        if (const auto now = state_at(placed, site.target); now.is_air()) std::cout << release << " did not stay: " << site.item << '\n';

    // So does an Anvil world.
    column_fixture::Directory dir;
    const auto exported = anvil::export_world(placed, bundle, dir.root / "world", {.expected_entity_namespace = space});
    require(exported.has_value(), exported ? std::string() : "export: " + exported.error());
    const auto imported = anvil::import_world(dir.root / "world", bundle, {.entity_namespace = space, .read_flat_biome = true, .read_mob_spawners = true});
    require(imported.has_value(), imported ? std::string() : "import: " + imported.error());
    std::size_t lost = 0;
    for (const auto& [at, raw] : placed.overworld().blocks)
        if (const auto back = state_at(imported->state, at); back.raw() != raw && ++lost <= 20)
            std::cout << std::format("{} at {} {} {}: {} came back as {}\n", release, at.x, at.y, at.z, block_notation(BlockState::decode(raw).value()), block_notation(back));
    require(!lost, std::format("{} blocks changed in the Anvil world", lost));
    const auto& before = placed.overworld().block_entities;
    const auto& after = imported->state.overworld().block_entities;
    std::size_t differ = 0;
    const auto names = [&](const auto& from, const auto& in, const char* what) {
        for (const auto& [at, box] : from)
            if (std::ranges::find(in, at, [](const auto& e) { return e.first; }) == in.end() && ++differ)
                std::cout << std::format("{} block entity {}: {}\n", release, what, block_notation(state_at(placed, at)));
    };
    // A spawner that was given no kind comes back without its empty record,
    // which means the same.
    auto kept = before;
    std::erase_if(kept, [&](const auto& e) { return is_passive_spawner(state_at(placed, e.first)) && !e.second.spawner; });
    require(kept.size() + 1 == before.size(), "one spawner was placed");
    names(kept, after, "lost");
    names(after, kept, "new");
    // And what is in them. Their order is only that of the file, which does
    // not say either when a hopper last ticked. A record that says no more
    // than its kind is what a block without one has.
    const auto says_nothing = [](const circuit::contracts::Blob& saved) {
        circuit::protocol::Reader in(saved.bytes());
        const auto record = circuit::protocol::nbt::read_network(in);
        return record && !in.remaining() && std::ranges::all_of(record->keys(), [&](const auto& key) {
            return key == "id" || (key == "components" && record->find(key)->keys().empty());
        });
    };
    for (const auto& [at, box] : kept) {
        const auto back = std::ranges::find(after, at, [](const auto& e) { return e.first; });
        if (back == after.end()) continue;
        auto copy = back->second;
        copy.order = box.order;
        copy.ticked = box.ticked;
        if (box.saved.empty() && !copy.saved.empty() && says_nothing(copy.saved)) copy.saved = {};
        if (copy != box && ++differ) std::cout << std::format("{} block entity changed: {}\n", release, block_notation(state_at(placed, at)));
    }
    require(!differ, std::format("{} block entities differ in the Anvil world", differ));

    // Every block goes again, and the world is still one that can be saved.
    world.open(imported->state);
    world.advance({ticket(1, {3, 3}, 5), SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0}, PlayerPresence{alice, {0.5, 90, 0.5}}});
    world.advance({PlayerMode{alice, 1}});
    std::size_t broken = 0, left = 0;
    for (const auto& site : sites) {
        if (state_at(placed, site.target).is_air()) continue;
        auto commands = scenes::stand(plain(Direction::up), alice, site.target);
        commands.push_back(PlayerBreak{alice, site.target});
        world.advance(std::move(commands));
        const auto now = world.strict->block(surface, site.target).value();
        ++broken;
        if (now.is_air() || now.is(BlockType::water)) continue;
        ++left;
        std::cout << std::format("{} not broken: {} is {}\n", release, site.item, block_notation(now));
    }
    require(!left, std::format("{} blocks were not broken", left));
    for (int i = 0; i < 3; ++i) world.advance();
    const auto cleared = keep("broken");
    for (const auto& [at, box] : cleared.overworld().block_entities)
        std::cout << std::format("{} block entity left: {}\n", release, block_notation(state_at(cleared, at)));
    require(cleared.overworld().block_entities.empty(), "nothing is left of the block entities");
    std::cout << std::format("{}: {} items placed, saved and {} broken\n", release, sites.size(), broken);
}

CIRCUIT_TEST("every block item is placed, saved, loaded and broken again (1.21.8)") { round_trip("1.21.8"); }
CIRCUIT_TEST("every block item is placed, saved, loaded and broken again (1.21.4)") { round_trip("1.21.4"); }
} // namespace
