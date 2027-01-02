// SPDX-License-Identifier: AGPL-3.0-only
// What an import cannot keep is named, and costs nothing beside it.
#include "saved_world.hpp"
#include "../../src/server/server_data.hpp"
#include "../../src/server/anvil_losses.hpp"
#include "../../src/server/storage_edit.hpp"
#include <circuit/gameplay/end_spike.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/server/anvil.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <chrono>
#include <cstdlib>
#include <format>
#include <fstream>
#include <map>
#include <optional>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
using namespace circuit::test;
using circuit::contracts::BundleRegistry;
using circuit::contracts::VersionBundle;
using saved_world::Tag;
using saved_world::TagType;
namespace fs = std::filesystem;
namespace server = circuit::server;
namespace anvil = server::anvil;
using Directory = column_fixture::Directory;
constexpr circuit::entity::Uuid realm{42, 9};

const VersionBundle& bundle_of(std::string_view release) {
    return **BundleRegistry::select_for_replay("java-" + std::string(release), circuit::contracts::portal_rules);
}

std::map<std::string, circuit::protocol::Bytes> contents(const fs::path& root) {
    std::map<std::string, circuit::protocol::Bytes> out;
    for (const auto& entry : fs::recursive_directory_iterator(root))
        if (entry.is_regular_file()) out.emplace(entry.path().lexically_relative(root).generic_string(), saved_world::bytes(entry.path()));
    return out;
}

// The options of `--import-anvil --substitute`.
anvil::ImportOptions options(const server::ServerData* data = nullptr) {
    anvil::ImportOptions in;
    in.unsupported = anvil::Unsupported::substitute;
    in.read_flat_biome = in.read_empty_flat = in.read_void_platform = true;
    in.read_tick_targets = in.read_passive_spawners = in.read_mob_spawners = true;
    in.read_dimensions = in.read_structure_settings = true;
    in.entity_namespace = realm;
    if (data) {
        in.players = anvil::PlayerFiles{data->recipe_book.get(), data->game.get()};
        in.components = data->components;
    }
    return in;
}

void initial_arena(const anvil::ImportResult& world) {
    using namespace circuit::gameplay;
    const auto seed = world.report.seed;
    require(world.state.end_fight == EndFight::initial(seed), "initial fight flags and full gateway order");
    // Only four of the ten pillars are in the recorded columns.
    const auto ring = end_spike::ring(seed);
    const auto& actors = world.state.level(circuit::contracts::DimensionId::the_end).entities;
    for (int i = 0; i < 4; ++i) {
        const auto p = ring[i].pedestal;
        const circuit::contracts::Vec3 above{p.x + .5, p.y + 1., p.z + .5};
        require(std::ranges::count_if(actors, [&](const Entity& e) {
            return e.kind == EntityKind::end_crystal && e.position == above &&
                   e.crystal().bottom && !e.crystal().beam && !e.crystal().invulnerable;
        }) == 1, "one unprotected crystal on its recorded pedestal");
    }
}

CIRCUIT_TEST("a world of the official servers imports with a named list of losses") {
    for (const auto& [world, release] : {std::pair{"1.21.4", "1.21.4"}, {"1.21.8", "1.21.8"}, {"1.21.4-opened-by-1.21.8", "1.21.8"}}) {
        const auto* jar = official_jar(std::string_view(release) == "1.21.4" ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto& bundle = bundle_of(release);
        const auto data = server::load_server_data(bundle, {jar, {}});
        require(data.has_value(), data ? "" : data.error());
        const auto source = saved_world::directory(world);
        const auto before = contents(source);
        const auto read = anvil::import_world(source, bundle, options(&*data));
        require(read.has_value(), read ? "" : std::format("{}: {}", world, read.error()));
        require(contents(source) == before, "the source is as it was");
        initial_arena(*read);
        std::map<std::string, std::size_t> counted;
        std::string lines;
        for (const auto& loss : read->report.losses) {
            counted[loss.kind] += loss.count;
            lines += anvil::loss_text(loss) + '\n';
        }
        require(counted == read->report.unsupported, "every counted loss has a place");
        const auto golden = saved_world::directory(std::string(world) + ".losses.txt");
        const auto expected = saved_world::bytes(golden);
        // A direct run can also export candidates. Never replace an existing
        // file, even through a link to the recordings.
        if (const char* out = std::getenv("CIRCUIT_LOSSES_OUT"); out && *out) {
            fs::create_directories(out);
            const auto file = fs::path(out) / golden.filename();
            std::ofstream candidate(file, std::ios::binary | std::ios::noreplace);
            candidate << lines;
            candidate.close();
            require(candidate.good(), "write a new candidate " + file.string());
        }
        const std::string_view wanted{reinterpret_cast<const char*>(expected.data()), expected.size()};
        std::size_t at = 0;
        while (at < lines.size() && at < wanted.size() && lines[at] == wanted[at]) ++at;
        const auto start = lines.rfind('\n', at ? at - 1 : 0) + 1;
        if (lines != wanted)
            note_fault(std::format("{}: first difference: {}", world, lines.substr(start, 300)), golden.string());
    }
}

// Entity files are regrouped by chunk. Only the local id and the random
// stream initialized from it can change between the two fresh imports.
void same_entity(const circuit::gameplay::Entity& actor, const std::vector<circuit::gameplay::Entity>& second,
                 std::string_view tag) {
    const auto copy = std::ranges::find(second, actor.uuid, &circuit::gameplay::Entity::uuid);
    require(copy != second.end(), std::format("reimport {}", tag));
    auto expected = actor;
    expected.id = copy->id;
    if (actor.seeded) {
        require(actor.own_random == circuit::gameplay::animal::birth_random(actor.id), std::format("fresh seed of {}", tag));
        expected.own_random = circuit::gameplay::animal::birth_random(copy->id);
    }
    require(expected == *copy, std::format("round trip of {}", tag));
}

const circuit::gameplay::Entity& same_actor(const circuit::gameplay::WorldDump& before,
                                          const circuit::gameplay::WorldDump& after, std::string_view tag) {
    const auto& first = before.overworld().entities;
    const auto& second = after.overworld().entities;
    const auto actor = std::ranges::find_if(first, [&](const auto& e) { return std::ranges::contains(e.tags().values(), tag); });
    require(actor != first.end(), std::format("import {}", tag));
    same_entity(*actor, second, tag);
    return *actor;
}

Tag recorded_actor(const fs::path& path, unsigned x, unsigned z, std::string_view label) {
    const auto column = column_fixture::read(path, "entities", x + 32 * z);
    for (const auto& actor : column.find("Entities")->items())
        if (const auto* tags = actor.find("Tags"); tags && std::ranges::contains(tags->items(), Tag::string(std::string(label))))
            return circuit::protocol::nbt::canonical(actor);
    throw std::runtime_error(std::format("no {} in {}", label, path.string()));
}

const circuit::gameplay::BlockEntity& same_block(const circuit::gameplay::WorldDump& before,
                                               const circuit::gameplay::WorldDump& after, int x, int z) {
    const auto at = [&](const auto& state) -> const circuit::gameplay::BlockEntity& {
        const auto& records = state.overworld().block_entities;
        const auto found = std::ranges::find_if(records, [&](const auto& entry) {
            return entry.first == circuit::contracts::BlockPos{x, -60, z};
        });
        require(found != records.end(), std::format("block entity at {} -60 {}", x, z));
        return found->second;
    };
    const auto& record = at(before);
    auto copy = at(after);
    copy.order = record.order; // assigned by the importer
    require(record == copy, std::format("round trip of block entity at {} -60 {}", x, z));
    return record;
}

// Such a world goes on in the engine, survives a save and leaves again. What
// an import kept is then all of Circuit's own.
CIRCUIT_TEST("a world of the official servers plays on and can be exported") {
    for (const auto& [world, release] : {std::pair{"1.21.4", "1.21.4"}, {"1.21.8", "1.21.8"}, {"1.21.4-opened-by-1.21.8", "1.21.8"}}) {
        const auto* jar = official_jar(std::string_view(release) == "1.21.4" ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto& bundle = bundle_of(release);
        const auto data = server::load_server_data(bundle, {jar, {}});
        require(data.has_value(), data ? "" : data.error());
        auto read = anvil::import_world(saved_world::directory(world), bundle, options(&*data));
        require(read.has_value(), read ? "" : read.error());
        auto& state = read->state;
        std::uint32_t number = 1000;
        for (const auto pos : read->report.forced_chunks)
            state.tickets.push_back({number++, pos, 0, circuit::contracts::TicketType::forced, 31, 0, {}});
        circuit::runtime::EngineOptions run;
        run.data = data->game;
        run.store_number = server::storage_edit::assign;
        run.chunk_lifecycle = circuit::runtime::ChunkLifecycle::live;
        run.flat_layers = read->report.flat_layers;
        int floor = bundle.world.min_y - 1;
        for (const auto& layer : run.flat_layers) floor += layer.height;
        run.overworld_spawn = {0, floor, 0};
        const auto engine = circuit::runtime::server_engine_factory()(bundle, read->report.seed, run, &state);
        const auto step = [&](const circuit::gameplay::WorldDump& now, std::string_view when) {
            const circuit::storage::Checkpoint kept{std::string(bundle.id), std::string(bundle.rules->id), read->report.seed, now, {}};
            require(circuit::storage::decode_checkpoint(circuit::storage::encode_checkpoint(kept)) == kept, when);
            Directory out;
            anvil::ExportOptions to;
            to.seed = read->report.seed;
            to.flat_layers = read->report.flat_layers;
            to.floor_y = floor;
            to.spawn = run.overworld_spawn;
            to.structures = read->report.structures;
            to.components = data->components;
            to.expected_entity_namespace = realm;
            to.write_dimensions = true;
            to.forced_chunks = read->report.forced_chunks;
            to.other_forced = read->report.other_forced;
            to.players = anvil::PlayerFiles{data->recipe_book.get(), data->game.get()};
            const auto target = out.root / "world";
            const auto saved = anvil::export_world(now, bundle, target, to);
            require(saved.has_value(), saved ? "" : std::format("{} {}: {}", world, when, saved.error()));
            auto strict = options(&*data);
            strict.unsupported = anvil::Unsupported::reject;
            const auto back = anvil::import_world(target, bundle, strict);
            require(back.has_value(), back ? "" : std::format("{} {}: {}", world, when, back.error()));
            if (when == "as imported") {
                const auto& equipped = same_actor(now, back->state, "f_zequip");
                const auto& gear = equipped.undead().loadout.get();
                require(gear.drop_chances == std::array{.1f, 2.f, .085f, .3f, 1.f, 0.f} &&
                        !gear.equipment[0].components.empty() && gear.equipment[3].empty(), "enchanted sword and empty leggings");
                require(!equipped.animal_name().empty() && equipped.animal_name_visible(), "clickable zombie name");
                if (bundle.protocol == 769) {
                    const auto& chest = same_block(now, back->state, 1, 28);
                    for (unsigned i = 4; i <= 17; ++i)
                        require(chest.slots.at(i).components.added().size() == 2, "both the name and the lore");
                    const auto& books = same_block(now, back->state, 3, 28);
                    require(!books.slots.at(16).components.empty() && !books.slots.at(19).components.empty(), "book and nested stack");
                    same_block(now, back->state, 3, 13);
                    same_block(now, back->state, 5, 28);
                    for (const auto& [x, z] : {std::pair{13, 13}, {23, 4}})
                        require(!same_block(now, back->state, x, z).components.empty(), "container name");
                    const auto& drop = same_actor(now, back->state, "f_item1");
                    require(!drop.item().stack.components.empty(), "dropped stack name");
                }
                const auto& sealed = same_block(now, back->state, 3, 4);
                require(sealed.loot && !sealed.components.empty(), "name and unopened loot on the same barrel");
                require(std::ranges::count_if(read->report.notes, [](const auto& line) {
                    return line.contains("lock preserved but not enforced");
                }) == 2, "the saved predicates are not access controls in Circuit");
                for (const int x : {5, 23}) {
                    const auto& locked = same_block(now, back->state, x, 4);
                    require(locked.components.added().size() == 2, "name and lock both retained");
                    const auto column = column_fixture::read(target, "region", x / 16);
                    const auto& boxes = column.find("block_entities")->items();
                    const auto box = std::ranges::find_if(boxes, [&](const Tag& b) {
                        return b.find("x")->integer() == x && b.find("z")->integer() == 4;
                    });
                    require(box != boxes.end() && box->find("lock") && box->find("lock")->find("items") &&
                            box->find("lock")->find("items")->text() == "minecraft:stick", "lock on the official field");
                }
                const auto& cage = same_block(now, back->state, 5, 13);
                require(cage.spawner && cage.spawner->delay == 50 && cage.plan && cage.plan->potentials.size() == 2 &&
                        cage.plan->potentials[0].weight == 3 && cage.plan->potentials[1].data.creature.id == "minecraft:horse" &&
                        cage.plan->current.creature.equipment == "minecraft:equipment/trial_chamber" &&
                        cage.plan->current.creature.drop_chance == .5f &&
                        cage.plan->current.light == circuit::contracts::cage_plan::LightRule{3, 3, 0, 7}, "weighted spawner and light rules");
                const auto* trial = same_block(now, back->state, 25, 13).trial.spawner();
                require(trial && trial->players.size() == 1 && trial->spawned == 2 && trial->radius == 9 &&
                        trial->cooldown == 99 && trial->selected && trial->selected->id == "minecraft:zombie", "active trial");
                const auto& cargo = same_actor(now, back->state, "f_cart1").minecart().load;
                const auto& cart = same_actor(now, back->state, "f_cart2").minecart().load;
                const auto rolling = recorded_actor(saved_world::directory(world), 3, 3, "f_cart2");
                require(cargo && cargo->slots.at(3).count == 4 && cart && cart->cage &&
                        cart->cage->delay == rolling.find("Delay")->integer(), "minecart cargo and spawner");
                const auto& banner = same_block(now, back->state, 5, 28).slots.at(19);
                require(banner.components.added().size() == 1, "mixed inline and registry banner patterns");
                if (world == std::string_view(release)) {
                    require(now.maps.size() == 1 && now.maps == back->state.maps, "map pixels, frame and banner");
                    require(now.scores.image() == back->state.scores.image(), "objectives, teams, slots and scores");
                    const auto board = saved_world::load(target / "data/scoreboard.dat");
                    const auto& definitions = board.find("data")->find("Objectives")->items();
                    const auto fixed = std::ranges::find_if(definitions, [](const auto& objective) {
                        return objective.find("Name")->text() == "b";
                    });
                    require(fixed != definitions.end() && fixed->find("format") && fixed->find("format")->find("value") &&
                            *fixed->find("format")->find("value") == Tag::string("N"), "plain fixed score on disk");
                    const auto owner = std::ranges::find_if(now.players, [](const auto& player) {
                        return player.player.hi == 0x83450b92796c35b3ULL && player.player.lo == 0x8382f4e4e7dac4ddULL;
                    });
                    require(owner != now.players.end() && owner->avatar && !owner->saved_boat.empty() &&
                            std::ranges::contains(back->state.players, *owner), "player and parked boat");
                    require(column_fixture::names(read->report, "83450b92", "player.ender_pearls"), "name the absent pearl");
                    const auto& map = now.maps.front();
                    require(map.frames.size() == 1 && map.banners.size() == 1 &&
                            map.banners.front().pos == circuit::contracts::BlockPos{31, -60, 92} &&
                            !map.banners.front().label.empty() && map.banners.front().dye == 0, "named white map banner");
                }
                const auto& natural = same_actor(now, back->state, "n_zombie");
                require(natural.undead().loadout.get().drop_chances[0] == .085f, "default on an empty hand");
                const auto original = saved_world::directory(world);
                require(recorded_actor(original, 2, 5, "n_zombie") == recorded_actor(target, 2, 5, "n_zombie"),
                        "natural attributes and damage history");
                if (bundle.protocol == 772)
                    require(recorded_actor(original, 0, 3, "f_zequip") == recorded_actor(target, 0, 3, "f_zequip"),
                            "all equipment and drop chances");
                const auto& arrow = same_actor(now, back->state, "f_arrow1").arrow();
                require(arrow.in_ground && arrow.life == 44 && arrow.shot && arrow.shot->critical &&
                        arrow.shot->shake == 3 && !arrow.shot->projectile.components.empty(), "tipped arrow in stone");
                auto embedded = recorded_actor(original, 1, 3, "f_arrow1");
                embedded.set("damage", Tag::double_(2.));
                embedded.set("PierceLevel", Tag::byte(0));
                require(embedded == recorded_actor(target, 1, 3, "f_arrow1"), "only damage and piercing change");
                const auto& ordinary = same_actor(now, back->state, "d_zombie");
                require(ordinary.undead().loadout.get().drop_chances[0] == (world == std::string_view("1.21.8") ? .085f : 0.f),
                        "explicit zeros survive an upgrade");
                const auto& villager = same_actor(now, back->state, "f_villager1").resident();
                require(villager.golem_delay == 55 && villager.last_slept == 77 && villager.profile.offers.size() == 1 &&
                        villager.inventory.size() == 1 && villager.gossips.size() == 1, "golem memory, trade, inventory and gossip");
                const auto librarian = recorded_actor(original, 2, 3, "f_villager1");
                const auto restored = recorded_actor(target, 2, 3, "f_villager1");
                for (const auto* field : {"Brain", "Offers", "Gossips", "Inventory"})
                    require(restored.find(field) && *restored.find(field) == *librarian.find(field), field);
                for (const auto* label : {"d_eye_of_ender", "f_eye1", "d_enderman", "f_enderman1", "f_rabbit1", "d_creeper", "f_creeper1", "d_iron_golem", "f_iron1", "d_spider", "d_cave_spider",
                                          "d_silverfish", "d_warden", "f_warden1", "d_slime", "f_slime1", "d_magma_cube"}) {
                    const auto& mob = same_actor(now, back->state, label);
                    if (world == std::string_view(release)) {
                        const auto column = circuit::contracts::chunk_of(circuit::contracts::block_of(mob.position));
                        require(recorded_actor(original, column.x, column.z, label) == recorded_actor(target, column.x, column.z, label),
                                std::format("all recorded fields of {} in {}", label, world));
                    }
                }
                for (const auto* label : {"n_pig", "n_horse", "n_villager", "f_sleeper", "d_end_crystal", "f_crystal1"})
                    same_actor(now, back->state, label);
                const auto& chicken = same_actor(now, back->state, "f_chicken1");
                require(chicken.animal().timers.egg_lay_time == 444 &&
                        column_fixture::names(read->report, "1.5 -60.0 58.5", "IsChickenJockey"), "laying clock survives");
                if (world != std::string_view(release)) {
                    using enum circuit::contracts::DimensionId;
                    using Kind = circuit::gameplay::EntityKind;
                    const auto family = [&](auto level, auto kind, unsigned count) {
                        unsigned found{};
                        for (const auto& e : now.level(level).entities)
                            if (e.kind == kind && (kind != Kind::villager || std::ranges::contains(e.tags().values(), "resident"))) {
                                same_entity(e, back->state.level(level).entities, "upgraded mob");
                                ++found;
                            }
                        require(found == count, "all upgraded actors with a legacy fire counter");
                    };
                    family(overworld, Kind::villager, 3);
                    family(the_nether, Kind::strider, 3);
                    family(the_end, Kind::end_crystal, 4);
                }
                const auto& affected = same_actor(now, back->state, "f_zeffect");
                const auto& z = affected.zombie();
                require(z.baby && z.can_break_doors && z.silent && z.invulnerable && z.glowing && z.no_gravity &&
                        z.restored_hurt == 3 && !z.hurt_time && z.activity.arrow_fire == 55 && z.health == 44.f && affected.maximum_health() >= 44.f &&
                        affected.gateway_wait == 33 && affected.air == 200 && affected.frozen_ticks == 20, "wounded baby zombie");
                const auto& effects = affected.animal_effects();
                require(effects.size() == 2 && effects[0].levels.size() == 2 && effects[0].levels[0].duration == 500 &&
                        effects[0].levels[1].duration == 900 && effects[1].levels[0].duration == -1, "hidden and permanent effects");
                for (const auto* part : {"DeathLootTable", "DeathLootTableSeed", "HasVisualFire", "minecraft:movement_speed",
                                         "minecraft:attack_damage"})
                    require(column_fixture::names(read->report, "3.5 -60.0 49.5", part), part);
                require(!column_fixture::names(read->report, "3.5 -60.0 49.5", "max_health"), "the raised maximum is kept");
            }
            // The official servers do not save lightning.
            for (const auto& level : now.levels)
                require(std::cmp_equal(back->state.level(level.dimension).entities.size(),
                                       std::ranges::count_if(level.entities, [](const auto& e) {
                                           return e.kind != circuit::gameplay::EntityKind::lightning_bolt; })),
                        std::format("{} {}: every entity of dimension {}", world, when, static_cast<int>(level.dimension)));
        };
        step(state, "as imported");
        engine->advance({});
        step(engine->dump(), "after a tick");
    }
}

// ---- damage

Tag object(std::initializer_list<std::pair<const char*, Tag>> fields) {
    auto out = Tag::compound();
    for (const auto& [key, value] : fields) out.set(key, value);
    return out;
}
Tag list(TagType type, std::initializer_list<Tag> values) {
    auto out = Tag::list(type);
    for (const auto& value : values) out.push(value);
    return out;
}
Tag s(std::string text) { return Tag::string(std::move(text)); }

Tag at(double x, double y, double z) {
    return list(TagType::double_, {Tag::double_(x), Tag::double_(y), Tag::double_(z)});
}

struct World {
    Directory dir;
    const VersionBundle& bundle;
    fs::path root{dir.root / "world"};
    explicit World(std::string_view release = "1.21.8") : bundle(bundle_of(release)) {
        fs::create_directories(root / "region");
        level({});
    }
    void level(std::initializer_list<std::pair<const char*, Tag>> fields) const {
        auto data = object({{"DataVersion", Tag::int_(bundle.data_version)}, {"Time", Tag::long_(1000)}});
        for (const auto& [key, value] : fields) data.set(key, value);
        saved_world::save(root / "level.dat", object({{"Data", data}}));
    }
    Tag column() const { return column_fixture::basic(bundle.data_version); }
    void entities(const std::vector<Tag>& records) const {
        auto actors = Tag::list(TagType::compound);
        for (const auto& record : records) actors.push(record);
        auto root_tag = object({{"DataVersion", Tag::int_(bundle.data_version)}, {"Position", Tag::int_array({0, 0})},
                                {"Entities", std::move(actors)}});
        circuit::protocol::Writer data;
        circuit::protocol::nbt::write_named(data, "", root_tag);
        const auto length = static_cast<std::int32_t>(data.bytes().size() + 1);
        const auto sectors = (length + 4 + 4095) / 4096;
        require(sectors < 256, "one record of a region");
        auto region = circuit::protocol::Writer{}.i32(0x200 | sectors).take();
        region.resize(8192);
        const auto record = circuit::protocol::Writer{}.i32(length).u8(3).raw(data.bytes()).take();
        region.insert(region.end(), record.begin(), record.end());
        region.resize(8192 + static_cast<std::size_t>(sectors) * 4096);
        saved_world::put(root / "entities/r.0.0.mca", region);
    }
    anvil::ImportResult read() const {
        auto result = anvil::import_world(root, bundle, options());
        require(result.has_value(), result ? "" : result.error());
        return std::move(*result);
    }
};

std::string all(const anvil::ImportReport& report) {
    std::string out;
    for (const auto& loss : report.losses) out += anvil::loss_text(loss) + '\n';
    return out;
}
void named(const anvil::ImportReport& report, std::string_view text) {
    require(all(report).contains(text), std::format("expected \"{}\" in:\n{}", text, all(report)));
}

CIRCUIT_TEST("undead fields are left out only on request and empty slots keep their chances") {
    World w;
    column_fixture::write(w.root, w.column());
    const auto source = saved_world::directory("1.21.8");
    auto zombie = recorded_actor(source, 0, 3, "f_zeffect");
    zombie.set("Pos", at(1, 70, 1));
    zombie.set("drop_chances", object({{"head", Tag::float_(0.f)}, {"legs", Tag::float_(.3f)}}));
    w.entities({zombie});
    auto strict = options();
    strict.unsupported = anvil::Unsupported::reject;
    const auto refused = anvil::import_world(w.root, w.bundle, strict);
    require(!refused && refused.error().contains("zombie"), "strict import refuses the loot table of its own");
    const auto kept = w.read();
    named(kept.report, "DeathLootTable");
    require(!all(kept.report).contains("max_health"), all(kept.report));
    require(kept.report.entities == 1, all(kept.report));
    const auto& gear = kept.state.overworld().entities.front().undead().loadout.get();
    require(gear.drop_chances == std::array{.085f, .085f, .085f, .3f, .085f, 0.f}, "chances survive a retry");

    auto pig = recorded_actor(source, 0, 2, "d_pig");
    pig.set("Pos", at(1, 70, 1));
    pig.set("drop_chances", object({{"legs", Tag::float_(.3f)}}));
    w.entities({pig});
    named(w.read().report, "minecraft:pig field drop_chances");
}

CIRCUIT_TEST("an unsupported warden listener is named and costs no neighboring creeper") {
    World w;
    column_fixture::write(w.root, w.column());
    const auto source = saved_world::directory("1.21.8");
    auto warden = recorded_actor(source, 0, 3, "f_warden1");
    warden.set("Pos", at(1, 70, 1));
    auto listener = *warden.find("listener");
    listener.set("event_delay", Tag::int_(2));
    warden.set("listener", listener);
    auto creeper = recorded_actor(source, 0, 3, "f_creeper1");
    creeper.set("Pos", at(3, 70, 1));
    w.entities({warden, creeper});
    auto strict = options();
    strict.unsupported = anvil::Unsupported::reject;
    const auto refused = anvil::import_world(w.root, w.bundle, strict);
    require(!refused && refused.error().contains("warden"), "no silent listener reset");
    const auto kept = w.read();
    named(kept.report, "entity minecraft:warden");
    const auto& actors = kept.state.overworld().entities;
    require(actors.size() == 1 && actors.front().kind == circuit::gameplay::EntityKind::creeper &&
            actors.front().creeper().powered && actors.front().creeper().fuse == 20, "charged creeper");
}

CIRCUIT_TEST("a cut off chunk record is named and the others are read") {
    World w;
    const auto file = w.root / "region/r.0.0.mca";
    column_fixture::write(w.root, w.column());
    auto region = saved_world::bytes(file);
    // A second column whose place is far outside the file.
    region[4 * 5 + 1] = std::byte{0x7f};
    region[4 * 5 + 3] = std::byte{1};
    saved_world::put(file, region);
    const auto read = w.read();
    require(read.report.chunks == 1, "the good column");
    named(read.report, "minecraft:overworld chunk 5 0: damaged chunk (its place is outside the file)");

    // The stream itself.
    region = saved_world::bytes(file);
    for (std::size_t i = 8192 + 40; i < 8192 + 60; ++i) region[i] = std::byte{0xff};
    saved_world::put(file, region);
    const auto broken = w.read();
    require(broken.report.chunks == 0, "a damaged stream");
    named(broken.report, "minecraft:overworld chunk 0 0: damaged chunk");

    region.resize(3000);
    saved_world::put(file, region);
    require(w.read().report.chunks == 0, "a file cut in its header");
}

CIRCUIT_TEST("a damaged level.dat falls back to the save before") {
    World w;
    w.level({{"LevelName", s("Before")}});
    fs::copy_file(w.root / "level.dat", w.root / "level.dat_old");
    saved_world::put(w.root / "level.dat", std::vector<std::byte>(100));
    const auto read = w.read();
    require(read.report.level_name == "Before", "the older file");
    named(read.report, "level.dat: newest level.dat (");
    saved_world::put(w.root / "level.dat_old", std::vector<std::byte>(100));
    require(!anvil::import_world(w.root, w.bundle, options()), "neither file");
}

CIRCUIT_TEST("a world that a running game holds is refused") {
    World w;
    const auto lock = w.root / "session.lock";
    saved_world::put(lock, std::vector<std::byte>(3));
    require(anvil::import_world(w.root, w.bundle, options()).has_value(), "a lock file that nobody holds");
    int ready[2], done[2];
    require(::pipe(ready) == 0 && ::pipe(done) == 0, "make pipes");
    const auto child = ::fork();
    require(child >= 0, "start the holder");
    if (child == 0) {
        ::close(done[1]);
        const int fd = ::open(lock.c_str(), O_RDWR);
        struct flock all{};
        all.l_type = F_WRLCK;
        all.l_whence = SEEK_SET;
        char c = ::fcntl(fd, F_SETLK, &all) == 0 ? 'y' : 'n';
        static_cast<void>(!::write(ready[1], &c, 1));
        static_cast<void>(!::read(done[0], &c, 1));
        ::_exit(0);
    }
    ::close(ready[1]);
    ::close(done[0]);
    char held{};
    const bool heard = ::read(ready[0], &held, 1) == 1;
    const auto refused = anvil::import_world(w.root, w.bundle, options());
    ::close(done[1]);
    ::close(ready[0]);
    ::waitpid(child, nullptr, 0);
    require(heard && held == 'y', "the holder took the lock");
    require(!refused && refused.error().contains("open in another program"), "a held world");
}

CIRCUIT_TEST("a saved file that cannot be read costs itself only") {
    World w;
    column_fixture::write(w.root, w.column());
    for (const auto* name : {"scoreboard", "random_sequences", "raids", "idcounts", "map_3", "chunks", "command_storage_demo"})
        saved_world::put(w.root / "data" / (std::string(name) + ".dat"), std::vector<std::byte>(20));
    saved_world::save(w.root / "data/map_4.dat", object({{"DataVersion", Tag::int_(w.bundle.data_version)},
        {"data", object({{"dimension", s("minecraft:overworld")}, {"xCenter", Tag::int_(64)}, {"zCenter", Tag::int_(64)}})}}));
    const auto read = w.read();
    require(read.report.chunks == 1 && read.state.maps.size() == 1 && read.state.maps[0].id == 4, "the readable rest");
    for (const auto* name : {"scoreboard", "random_sequences", "raids", "idcounts", "map_3", "chunks", "command_storage_demo"})
        named(read.report, std::format("data/{}.dat: ", name));
}

CIRCUIT_TEST("settings without a counterpart are named") {
    World w;
    w.level({{"hardcore", Tag::boolean(true)}, {"DifficultyLocked", Tag::boolean(true)}, {"BorderSize", Tag::double_(500)},
             {"GameRules", object({{"randomTickSpeed", s("many")}, {"keepInventory", s("true")}})},
             {"DataPacks", object({{"Enabled", list(TagType::string, {s("vanilla"), s("file/arena")})},
                                   {"Disabled", Tag::list(TagType::end)}})}});
    const auto read = w.read();
    for (const auto* text : {"level.dat: locked difficulty", "level.dat: game rule randomTickSpeed ("})
        named(read.report, text);
    require(std::ranges::any_of(read.report.notes, [](const auto& note) { return note.contains("data pack file/arena"); }),
            "a remark on the selected pack");
    require(read.state.host_rules.hardcore && read.state.border.size() == 500, "hardcore and the border are kept");
    require(read.state.game_rules.contains("keepInventory"), "the valid rule");
    auto strict = options();
    strict.unsupported = anvil::Unsupported::reject;
    const auto refused = anvil::import_world(w.root, w.bundle, strict);
    require(!refused && refused.error().contains("level.dat: locked difficulty"), "the default refuses and names the place");
}

CIRCUIT_TEST("an unknown property, biome or section leaves the rest of the column") {
    World w;
    auto column = w.column();
    const auto section = [](int y, Tag states, const char* biome) {
        return object({{"Y", Tag::byte(static_cast<std::int8_t>(y))}, {"block_states", std::move(states)},
                       {"biomes", object({{"palette", list(TagType::string, {s(biome)})}})}});
    };
    const auto palette = [](Tag state) { return object({{"palette", list(TagType::compound, {std::move(state)})}}); };
    column.set("sections", list(TagType::compound, {
        section(0, palette(object({{"Name", s("minecraft:oak_log")}, {"Properties", object({{"axis", s("x")}, {"glow", s("1")}})}})), "minecraft:plains"),
        section(1, palette(object({{"Name", s("minecraft:stone")}})), "demo:moon"),
        section(2, object({{"palette", s("nothing")}}), "minecraft:plains"),
        section(3, palette(object({{"Name", s("demo:ruby")}})), "minecraft:plains")}));
    column_fixture::write(w.root, column);
    const auto read = w.read();
    require(read.report.chunks == 1, "the column");
    named(read.report, "minecraft:overworld block 0 0 0: block minecraft:oak_log x4096 (the first in its section; read as minecraft:oak_log[axis=x])");
    named(read.report, "block demo:ruby x4096");
    named(read.report, "minecraft:overworld chunk 0 0: biomes of a chunk (");
}

CIRCUIT_TEST("an unknown biome is plains and the others of its section stay") {
    World w;
    auto column = w.column();
    auto sections = list(TagType::compound, {});
    const auto shape = w.bundle.shape({});
    const std::array<std::int64_t, 1> halves{static_cast<std::int64_t>(0xAAAAAAAAAAAAAAAAULL)};
    for (int y = shape.min_y >> 4; y < (shape.min_y >> 4) + shape.sections(); ++y) {
        auto biomes = object({{"palette", list(TagType::string, {s("demo:moon"), s("minecraft:desert")})}});
        biomes.set("data", Tag::long_array({halves[0]}));
        sections.push(object({{"Y", Tag::byte(static_cast<std::int8_t>(y))}, {"biomes", std::move(biomes)}}));
    }
    column.set("sections", std::move(sections));
    column_fixture::write(w.root, column);
    const auto read = w.read();
    named(read.report, "minecraft:overworld chunk 0 0: biomes of a chunk (demo:moon; plains there)");
    const auto& biomes = read.state.level({}).chunks.at(0).biomes;
    std::map<std::string, std::size_t> cells;
    for (const auto index : biomes.cells()) ++cells[biomes.palette()[index]];
    const auto half = static_cast<std::size_t>(shape.sections()) * 32;
    require(cells == std::map<std::string, std::size_t>{{"minecraft:desert", half}, {"minecraft:plains", half}}, "each cell alone");
}

CIRCUIT_TEST("a finished column of an older world is named at any stage") {
    World w;
    const auto lost = [&](std::initializer_list<std::pair<const char*, Tag>> fields, std::string_view text) {
        auto column = w.column();
        for (const auto& [key, value] : fields) column.set(key, value);
        column_fixture::write(w.root, column);
        const auto read = w.read();
        require(read.report.chunks == 0, "not read");
        named(read.report, text);
    };
    const auto lower = object({{"target_status", s("minecraft:full")}});
    lost({{"Status", s("minecraft:structure_starts")}, {"below_zero_retrogen", lower}, {"DataVersion", Tag::int_(3465)}},
         "minecraft:overworld chunk 0 0: chunk of DataVersion 3465 (finished in a lower world)");
    lost({{"Status", s("minecraft:structure_starts")}, {"below_zero_retrogen", lower},
          {"structures", object({{"starts", Tag::compound()}, {"References", Tag::compound()}})}},
         "minecraft:overworld chunk 0 0: chunk below_zero_retrogen (finished in a lower world, stage minecraft:structure_starts");
    lost({{"Status", s("full")}, {"DataVersion", Tag::int_(3465)}}, "minecraft:overworld chunk 0 0: chunk of DataVersion 3465");
    auto short_name = w.column();
    short_name.set("Status", s("full"));
    column_fixture::write(w.root, short_name);
    require(w.read().report.chunks == 1, "a stage without its namespace");
}

CIRCUIT_TEST("a mob with thousands of unknown fields is refused at once") {
    World w;
    auto column = w.column();
    column_fixture::write(w.root, column);
    auto cow = object({{"id", s("minecraft:cow")}, {"UUID", Tag::int_array({1, 2, 3, 4})}, {"Pos", at(1, 70, 1)}});
    for (int i = 0; i < 10'000; ++i) cow.set(std::format("f{}", i), Tag::byte(1));
    w.entities({cow});
    const auto start = std::chrono::steady_clock::now();
    const auto read = w.read();
    require(read.report.entities == 0 && std::chrono::steady_clock::now() - start < std::chrono::seconds(10), "bounded tries");
    named(read.report, "entity minecraft:cow");
}

CIRCUIT_TEST("a refusal shows three places of each kind") {
    World w;
    column_fixture::write(w.root, w.column());
    std::vector<Tag> lost;
    for (int i = 0; i < 20; ++i)
        lost.push_back(object({{"id", s("demo:orb")}, {"UUID", Tag::int_array({1, 2, 3, 40 + i})}, {"Pos", at(1 + i % 8, 70, 1 + i / 8)}}));
    w.entities(lost);
    const auto read = w.read();
    require(read.report.losses.size() == 20 && read.report.unsupported.at("entity demo:orb") == 20, "all are listed");
    auto strict = options();
    strict.unsupported = anvil::Unsupported::reject;
    const auto refused = anvil::import_world(w.root, w.bundle, strict);
    require(!refused && refused.error().contains("entity demo:orb (20)") && refused.error().contains("and 17 more places"),
            refused ? "" : refused.error());
}

CIRCUIT_TEST("a long list of losses keeps the first places of every kind") {
    anvil::LossList list(5);
    for (int i = 0; i < 100; ++i)
        for (const auto* kind : {"a", "b"}) list.add({std::to_string(i), kind, {}, {}, 2});
    require(list.summary() == "\n  a (200)\n    0: a x2\n    1: a x2\n    2: a x2\n    and 97 more places"
                              "\n  b (200)\n    0: b x2\n    1: b x2\n    2: b x2\n    and 97 more places", list.summary());
    const auto kept = list.take();
    std::map<std::string, std::size_t> counted;
    for (const auto& loss : kept) counted[loss.kind] += loss.count;
    require(kept.size() == 6 + 5 + 2 && counted == std::map<std::string, std::size_t>{{"a", 200}, {"b", 200}}, "all are counted");
}

CIRCUIT_TEST("mobs over a chunk that cannot be read are named") {
    World w;
    column_fixture::write(w.root, w.column());
    auto region = saved_world::bytes(w.root / "region/r.0.0.mca");
    for (std::size_t i = 8192 + 40; i < 8192 + 60; ++i) region[i] = std::byte{0xff};
    saved_world::put(w.root / "region/r.0.0.mca", region);
    w.entities({object({{"id", s("minecraft:cow")}, {"UUID", Tag::int_array({1, 2, 3, 4})}, {"Pos", at(1, 70, 1)}, {"CustomName", s("Rex")}})});
    named(w.read().report, "minecraft:overworld at 1.0 70.0 1.0, minecraft:cow \"Rex\": entity minecraft:cow");
}

CIRCUIT_TEST("a chunk in the place of another is read there") {
    World w;
    auto column = w.column();
    column.set("xPos", Tag::int_(7));
    column_fixture::write(w.root, column);
    const auto read = w.read();
    require(read.report.chunks == 1, "the column");
    named(read.report, "minecraft:overworld chunk 0 0: chunk stored in the place of another (saved as chunk 7 0)");
}

Tag dropped(std::optional<Tag> uuid, double x) {
    auto out = object({{"id", s("minecraft:item")}, {"Pos", at(x, 70, 1)}, {"Motion", at(0, 0, 0)},
                       {"Item", object({{"id", s("minecraft:stone")}, {"count", Tag::int_(1)}})}, {"Age", Tag::short_(0)},
                       {"PickupDelay", Tag::short_(0)}, {"Health", Tag::short_(5)}});
    if (uuid) out.set("UUID", *uuid);
    return out;
}

CIRCUIT_TEST("entities without a usable identity get one") {
    World w;
    column_fixture::write(w.root, w.column());
    const auto id = Tag::int_array({1, 2, 3, 4});
    w.entities({dropped(id, 1), dropped(id, 2), dropped({}, 3), dropped(Tag::int_array({0, 0, 0, 0}), 4)});
    const auto read = w.read();
    // Of two with one UUID the official servers keep the first.
    require(read.report.entities == 3, all(read.report));
    named(read.report, "minecraft:overworld at 2.0 70.0 1.0, minecraft:item: entity identity (");
    named(read.report, "at 3.0 70.0 1.0");
    named(read.report, "at 4.0 70.0 1.0");
    const auto again = w.read();
    for (std::size_t i = 0; i < 3; ++i)
        require(read.state.level({}).entities[i].uuid == again.state.level({}).entities[i].uuid, "the same identity in each import");
}

CIRCUIT_TEST("the riders of a body that cannot be read stand at their places") {
    World w;
    column_fixture::write(w.root, w.column());
    auto carrier = dropped(Tag::int_array({1, 2, 3, 4}), 5);
    carrier.set("Passengers", list(TagType::compound, {dropped(Tag::int_array({1, 2, 3, 5}), 5)}));
    auto lost = object({{"id", s("minecraft:nothing")}, {"UUID", Tag::int_array({1, 2, 3, 6})}, {"Pos", at(8, 70, 8)},
                        {"CustomName", s("Rex")}, {"Owner", Tag::int_array({1, 2, 3, 7})}});
    lost.set("Passengers", list(TagType::compound, {dropped(Tag::int_array({1, 2, 3, 8}), 8)}));
    w.entities({carrier, lost});
    const auto read = w.read();
    require(read.report.entities == 3, all(read.report));
    require(std::as_const(read.state).level({}).entities.front().aboard.read().seats.size() == 1, "an item rides an item");
    named(read.report, "minecraft:overworld at 8.0 70.0 8.0, minecraft:nothing \"Rex\", owner 00000001-0000-0002-0000-000300000007: "
                       "entity minecraft:nothing");
}

CIRCUIT_TEST("an item keeps all but its unknown component") {
    World w;
    column_fixture::write(w.root, w.column());
    auto stack = dropped(Tag::int_array({1, 2, 3, 4}), 5);
    stack.set("Item", object({{"id", s("minecraft:stone")}, {"count", Tag::int_(500)},
                              {"components", object({{"demo:glow", Tag::int_(1)}, {"minecraft:repair_cost", Tag::int_(3)}})}}));
    w.entities({stack});
    const auto read = w.read();
    require(read.report.entities == 1, all(read.report));
    const auto& item = read.state.level({}).entities[0].item().stack;
    require(item.count == 1 && !item.components.empty(), "one stone with its repair cost");
    named(read.report, "item component demo:glow");
    named(read.report, "item count 500");
}

// One block with its record in the corner of the column.
void put_block(const World& w, const char* name, Tag properties, Tag record) {
    record.set("x", Tag::int_(0));
    record.set("y", Tag::int_(0));
    record.set("z", Tag::int_(0));
    std::vector<std::int64_t> cells(256);
    cells[0] = 1;
    const auto states = object({{"palette", list(TagType::compound, {object({{"Name", s("minecraft:air")}}),
                                                                     object({{"Name", s(name)}, {"Properties", std::move(properties)}})})},
                                {"data", Tag::long_array(std::move(cells))}});
    auto column = w.column();
    column.set("sections", list(TagType::compound, {object({{"Y", Tag::byte(0)}, {"block_states", states},
                               {"biomes", object({{"palette", list(TagType::string, {s("minecraft:plains")})}})}})}));
    column.set("block_entities", list(TagType::compound, {std::move(record)}));
    column_fixture::write(w.root, column);
}
Tag stored(int slot, const char* id, int count) {
    return object({{"Slot", Tag::byte(static_cast<std::int8_t>(slot))}, {"id", s(id)}, {"count", Tag::int_(count)}});
}
// The kinds of loss of the block itself; the column around it is not complete.
std::vector<std::string> lost_of(const anvil::ImportReport& report, const std::string& kind) {
    std::vector<std::string> out;
    for (const auto& [name, count] : report.unsupported)
        if (name.starts_with(kind + " ")) out.push_back(name);
    return out;
}
const circuit::gameplay::BlockEntity& only_record(const anvil::ImportResult& read) {
    const auto& records = read.state.level(circuit::contracts::DimensionId::overworld).block_entities;
    require(records.size() == 1, all(read.report));
    return records.front().second;
}

// What both official servers answer is in the probe storage/saved_blocks.
CIRCUIT_TEST("the last item of a container slot stays and the others are named") {
    for (const auto* release : {"1.21.4", "1.21.8"})
        for (const auto* kind : {"chest", "barrel", "furnace", "hopper"}) {
            const World w(release);
            const auto facing = object({{"facing", s("north")}});
            const auto put = [&](std::initializer_list<Tag> items) {
                put_block(w, (std::string("minecraft:") + kind).c_str(), facing,
                          object({{"id", s(std::string("minecraft:") + kind)}, {"Items", list(TagType::compound, items)}}));
            };
            put({stored(2, "minecraft:dirt", 2), stored(0, "minecraft:apple", 1), stored(2, "minecraft:stone", 3)});
            auto read = w.read();
            const auto item = [](const char* name) { return circuit::gameplay::items::by_name(name).value(); };
            require(only_record(read).slots[2] == circuit::contracts::ItemStack{item("minecraft:stone"), 3} &&
                    only_record(read).slots[0] == circuit::contracts::ItemStack{item("minecraft:apple"), 1}, "the last one");
            named(read.report, std::format("minecraft:dirt: {} slot used twice (slot 2, taken by minecraft:stone)", kind));
            require(lost_of(read.report, kind) == std::vector<std::string>{std::string(kind) + " slot used twice"}, all(read.report));
            auto strict = options();
            strict.unsupported = anvil::Unsupported::reject;
            const auto refused = anvil::import_world(w.root, w.bundle, strict);
            require(!refused && refused.error().contains("slot used twice"), "the default imports nothing");

            // An item that cannot be read empties the slot in 1.21.4 only.
            put({stored(2, "minecraft:dirt", 2), stored(2, "demo:nothing", 3)});
            read = w.read();
            const bool emptied = std::string_view(release) == "1.21.4";
            require(only_record(read).slots[2] == (emptied ? circuit::contracts::ItemStack{} : circuit::contracts::ItemStack{item("minecraft:dirt"), 2}), "the slot of an unknown item");
            require(read.report.unsupported.contains(std::string(kind) + " slot used twice") == emptied, all(read.report));

            put({stored(0, "minecraft:dirt", 2), stored(1, "minecraft:dirt", 2)});
            require(lost_of(w.read().report, kind).empty(), "an ordinary container");
        }
}

CIRCUIT_TEST("a furnace keeps its whole recipe history and names what it cannot keep") {
    for (const auto* release : {"1.21.4", "1.21.8"}) {
        const World w(release);
        const auto facing = object({{"facing", s("north")}, {"lit", s("false")}});
        const auto put = [&](Tag used, int total) {
            put_block(w, "minecraft:furnace", facing, object({{"id", s("minecraft:furnace")}, {"RecipesUsed", std::move(used)},
                                                              {"cooking_total_time", Tag::int_(total)}}));
        };
        const std::string nested = "demo:" + std::string(300, 'a') + "/glass";
        put(object({{nested.c_str(), Tag::int_(4)}, {"stone", Tag::int_(2)}, {"minecraft:brick", Tag::byte(7)}}), 32767);
        auto read = w.read();
        require(only_record(read).recipes_used == std::vector<std::pair<std::string, std::int32_t>>{
                    {nested, 4}, {"minecraft:brick", 7}, {"minecraft:stone", 2}}, "full names in order");
        require(only_record(read).cook_total == 32767 && lost_of(read.report, "furnace").empty(), all(read.report));

        put(object({{"stone", Tag::int_(2)}, {"minecraft:stone", Tag::int_(5)}, {"No Name", Tag::int_(3)},
                    {"minecraft:glass", s("3")}, {"minecraft:brick", Tag::int_(-4)}}), 40000);
        read = w.read();
        require(only_record(read).recipes_used == std::vector<std::pair<std::string, std::int32_t>>{
                    {"minecraft:stone", w.bundle.protocol == 769 ? 2 : 5}}, "one count for a recipe");
        for (const auto* loss : {"two counts for minecraft:stone", "recipe No Name", "recipe minecraft:glass", "recipe minecraft:brick",
                                 "furnace time (cooking_total_time -25536)"})
            named(read.report, loss);
    }
}

CIRCUIT_TEST("a folder of the world that is not a folder stops the import") {
    for (const auto* area : {"region", "entities", "poi", "data", "playerdata"})
        for (const bool link : {false, true}) {
            const World w;
            fs::remove_all(w.root / area);
            if (link) fs::create_symlink(w.dir.root / "gone", w.root / area);
            else saved_world::put(w.root / area, std::vector<std::byte>(3));
            const auto read = anvil::import_world(w.root, w.bundle, options());
            require(!read && read.error().contains(area), std::format("{} as a {}", area, link ? "broken link" : "file"));
            // A link to a folder is that folder.
            if (!link) continue;
            fs::create_directories(w.dir.root / "gone");
            require(anvil::import_world(w.root, w.bundle, options()).has_value(), "a good link");
        }
    const World w;
    fs::remove_all(w.root / "region");
    require(w.read().report.chunks == 0, "an absent folder holds nothing");
    fs::create_directories(w.root / "entities");
    fs::create_symlink(w.dir.root / "gone", w.root / "entities/r.0.0.mca");
    const auto read = anvil::import_world(w.root, w.bundle, options());
    require(!read && read.error().contains("r.0.0.mca"), "a region file that leads nowhere");
    fs::remove(w.root / "entities/r.0.0.mca");
    fs::create_directories(w.root / "data");
    fs::create_symlink(w.dir.root / "gone", w.root / "data/map_0.dat");
    named(w.read().report, "data/map_0.dat: unreadable file (a link without a target)");
}
} // namespace
