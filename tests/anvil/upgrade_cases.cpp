// SPDX-License-Identifier: AGPL-3.0-only
// Worlds of Java Edition 1.21.4 opened as 1.21.8, against what the official 1.21.8 server made of the same world.
#include "saved_world.hpp"
#include "../../src/server/anvil_knowledge.hpp"
#include "../../src/server/anvil_statistics.hpp"
#include "../../src/server/anvil_upgrade.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/server/anvil.hpp>

namespace {
using namespace circuit::test;
using circuit::contracts::BundleRegistry;
using saved_world::Tag;
using saved_world::TagType;
namespace server = circuit::server;
namespace anvil = server::anvil;
namespace upgrade = server::anvil::upgrade;
using circuit::protocol::nbt::canonical;

const Tag& at(const Tag& tag, std::initializer_list<std::string_view> path) {
    const Tag* now = &tag;
    for (const auto key : path) {
        now = now->find(key);
        require(now != nullptr, std::string(key));
    }
    return *now;
}

CIRCUIT_TEST("saved data of 1.21.4 takes the form that 1.21.8 gives it") {
    const auto before = saved_world::directory("1.21.4"), after = saved_world::directory("1.21.4-opened-by-1.21.8");
    const auto raised = [&](const char* file) {
        const std::filesystem::path path(file);
        return upgrade::raise(saved_world::load(before / path), upgrade::Record::saved_data, path.stem().string());
    };
    // The order of the tickets is that of a hash table in both files.
    const auto tickets = [](const Tag& root) {
        std::vector<std::vector<std::int64_t>> out;
        for (const auto& ticket : at(root, {"data", "tickets"}).items()) {
            require(at(ticket, {"type"}).text() == "minecraft:forced" && at(ticket, {"level"}).integer() == 31, "a forced ticket");
            out.push_back(at(ticket, {"chunk_pos"}).array());
        }
        std::ranges::sort(out);
        return out;
    };
    const auto areas = raised("data/chunks.dat"), official = saved_world::load(after / "data/chunks.dat");
    require(tickets(areas) == tickets(official) && tickets(areas).size() == 24, "forced areas");
    require(at(areas, {"DataVersion"}) == at(official, {"DataVersion"}), "the new data version");

    const auto raids = raised("data/raids.dat"), other = saved_world::load(after / "data/raids.dat");
    require(at(raids, {"data", "next_id"}) == at(other, {"data", "next_id"}), "raid counter");
    const auto& raid = at(raids, {"data", "raids"}).items().at(0);
    const auto& same = at(other, {"data", "raids"}).items().at(0);
    require(raid.keys().size() == same.keys().size(), "every field of a raid");
    // One tick passed between the two saves and ended the raid.
    for (const auto* key : {"id", "center", "started", "group_count", "groups_spawned", "raid_omen_level", "total_health",
                            "post_raid_ticks", "heroes_of_the_village"})
        require(at(raid, {key}) == at(same, {key}), key);
}

Tag record(std::initializer_list<std::pair<const char*, Tag>> fields) {
    auto out = Tag::compound();
    for (const auto& [name, value] : fields) out.set(name, value);
    return out;
}
Tag list(Tag entry) {
    auto out = Tag::list(entry.type());
    out.push(std::move(entry));
    return out;
}
Tag word(const char* text) { return Tag::string(text); }

CIRCUIT_TEST("a creaking heart of 1.21.4 keeps its state as 1.21.8 names it") {
    const auto heart = [](const char* active) {
        return record({{"Name", word("minecraft:creaking_heart")}, {"Properties", record({{"active", word(active)}, {"axis", word("y")}})}});
    };
    for (const auto& [active, state] : {std::pair{"false", "uprooted"}, std::pair{"true", "awake"}}) {
        const auto chunk = upgrade::raise(
            record({{"DataVersion", Tag::int_(4189)}, {"sections", list(record({{"block_states", record({{"palette", list(heart(active))}})}}))}}),
            upgrade::Record::chunk);
        const auto& held = at(at(chunk, {"sections"}).items().at(0), {"block_states", "palette"}).items().at(0);
        require(at(held, {"Properties", "creaking_heart_state"}).text() == state, "the state in a chunk");
        require(!at(held, {"Properties"}).find("active") && at(held, {"Properties", "axis"}).text() == "y", "the other properties");
        const auto entities = upgrade::raise(
            record({{"Entities", list(record({{"id", word("minecraft:block_display")}, {"block_state", heart(active)}}))}}),
            upgrade::Record::entities);
        require(at(at(entities, {"Entities"}).items().at(0), {"block_state", "Properties", "creaking_heart_state"}).text() == state,
                "the state in a display");
    }
}

CIRCUIT_TEST("records that commands wrote into items of 1.21.4 open as the official 1.21.8 server opens them") {
    const auto stack = [](const char* id, Tag components) {
        return record({{"id", word(id)}, {"count", Tag::int_(1)}, {"components", std::move(components)}});
    };
    const auto opened = [](Tag block) {
        const auto chunk = upgrade::raise(record({{"block_entities", list(std::move(block))}}), upgrade::Record::chunk);
        return at(chunk, {"block_entities"}).items().at(0);
    };
    const auto chest = [&](Tag item) {
        return at(opened(record({{"id", word("minecraft:chest")}, {"Items", list(std::move(item))}})), {"Items"}).items().at(0);
    };
    require(at(chest(stack("minecraft:pig_spawn_egg", record({{"minecraft:entity_data", record({{"id", word("pig")}})}}))),
               {"components", "minecraft:entity_data", "id"}).text() == "minecraft:pig", "a creature without a namespace");
    const auto picture = chest(stack("minecraft:painting",
        record({{"minecraft:entity_data", record({{"id", word("painting")}, {"variant", word("kebab")}})},
                {"minecraft:hide_additional_tooltip", Tag::compound()}})));
    require(at(picture, {"components", "minecraft:painting/variant"}).text() == "kebab", "the picture");
    require(at(picture, {"components", "minecraft:tooltip_display", "hidden_components"}).items().at(0).text() == "minecraft:painting/variant",
            "the picture stays hidden");
    require(!chest(stack("minecraft:painting", record({{"minecraft:entity_data", record({{"id", word("painting")}})}}))).find("components"),
            "a painting without a picture is a plain one");
    const auto spawner = opened(record({{"id", word("minecraft:mob_spawner")},
        {"SpawnData", record({{"entity", record({{"id", word("minecraft:potion")}, {"Item", record({{"id", word("lingering_potion")}})}})}})}}));
    require(at(spawner, {"SpawnData", "entity", "id"}).text() == "minecraft:lingering_potion", "the kind of a thrown potion");
    const auto vault = opened(record({{"id", word("minecraft:vault")},
        {"config", record({{"key_item", stack("minecraft:stone", record({{"minecraft:custom_name", word("\"k\"")}}))}})}}));
    require(at(vault, {"config", "key_item", "components", "minecraft:custom_name"}).text() == "k", "the name of a key");
}

CIRCUIT_TEST("a world of 1.21.4 imports as 1.21.8 without a loss for its age") {
    const auto* jar = official_jar("CIRCUIT_VANILLA_JAR_1_21_8");
    if (!jar) return;
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.8", circuit::contracts::portal_rules);
    const auto data = server::load_server_data(bundle, {jar, {}});
    require(data.has_value(), data ? "" : data.error());
    anvil::ImportOptions in;
    in.unsupported = anvil::Unsupported::substitute;
    in.read_flat_biome = in.read_empty_flat = in.read_void_platform = true;
    in.read_tick_targets = in.read_passive_spawners = in.read_mob_spawners = true;
    in.read_dimensions = in.read_structure_settings = true;
    in.entity_namespace = circuit::entity::Uuid{42, 9};
    in.players = anvil::PlayerFiles{data->recipe_book.get(), data->game.get()};
    in.components = data->components;
    const auto read = anvil::import_world(saved_world::directory("1.21.4"), bundle, in);
    require(read.has_value(), read ? "" : read.error());
    for (const auto& loss : read->report.losses) {
        const auto text = anvil::loss_text(loss);
        require(!loss.kind.contains("DataVersion") && !text.contains("statistics DataVersion") &&
                !text.contains("incompatible player advancements"), text);
    }
    require(read->report.forced_chunks.size() == 24, "forced areas");
}

CIRCUIT_TEST("statistics and advancements of 1.21.4 count on in 1.21.8") {
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.8", circuit::contracts::portal_rules);
    const auto& former = **BundleRegistry::select_for_replay("java-1.21.4", circuit::contracts::portal_rules);
    const auto text = [](std::filesystem::path file) {
        const auto raw = saved_world::bytes(saved_world::directory("1.21.4") / file);
        return std::string(reinterpret_cast<const char*>(raw.data()), raw.size());
    };
    const auto renamed = [](std::string from) {
        const auto at = from.find("4189");
        require(at != std::string::npos, "the version of the older release");
        return from.replace(at, 4, "4440");
    };
    for (const auto* player : {"404198aa-cc64-3021-9fdf-8766c0d0096c.json", "83450b92-796c-35b3-8382-f4e4e7dac4dd.json"}) {
        const auto saved = text(std::filesystem::path("stats") / player);
        const auto read = anvil::players::read_statistics(saved, bundle), same = anvil::players::read_statistics(renamed(saved), bundle);
        require(read && same && *read == *same && !(*read == circuit::contracts::Statistics{}), "the counts of a player");
        require(!anvil::players::read_statistics(renamed(saved), former), "no way back");
    }
    const auto* jar = official_jar("CIRCUIT_VANILLA_JAR_1_21_8");
    if (!jar) return;
    const auto data = server::load_server_data(bundle, {jar, {}});
    require(data.has_value(), data ? "" : data.error());
    const auto progress = [&](const std::string& file) {
        circuit::gameplay::PlayerInventory out;
        const auto read = anvil::players::read_progress(out, nullptr, file, bundle, {data->recipe_book.get(), data->game.get()},
                                                        [](std::string_view, std::string_view) {});
        require(read.has_value(), read ? "" : read.error());
        return out.knowledge;
    };
    const auto saved = text("advancements/83450b92-796c-35b3-8382-f4e4e7dac4dd.json");
    const auto read = progress(saved);
    require(read == progress(renamed(saved)) && !read.data().advancements.empty(), "the advancements of a player");
}

CIRCUIT_TEST("a player of 1.21.4 keeps what is worn and the way home in the form of 1.21.8") {
    const std::filesystem::path file = "playerdata/83450b92-796c-35b3-8382-f4e4e7dac4dd.dat";
    // The same scene was played on both releases.
    const auto now = upgrade::raise(saved_world::load(saved_world::directory("1.21.4") / file), upgrade::Record::player);
    const auto official = saved_world::load(saved_world::directory("1.21.8") / file);
    for (const auto* key : {"DataVersion", "equipment", "fall_distance"}) require(canonical(at(now, {key})) == canonical(at(official, {key})), key);
    for (const auto* key : {"pos", "angle", "forced"}) require(at(now, {"respawn", key}) == at(official, {"respawn", key}), key);
    for (const auto* old : {"FallDistance", "SpawnX", "SpawnY", "SpawnZ", "SpawnAngle", "SpawnForced", "SpawnDimension"})
        require(!now.find(old), old);
    const auto slots = [](const Tag& player) {
        std::vector<std::int64_t> out;
        for (const auto& stack : at(player, {"Inventory"}).items()) out.push_back(at(stack, {"Slot"}).integer());
        std::ranges::sort(out);
        return out;
    };
    require(slots(now) == slots(official), "the slots left in the inventory");
}
} // namespace
