// SPDX-License-Identifier: AGPL-3.0-only
// Worlds of Java Edition 1.21.4 opened as 1.21.8, against what the official 1.21.8 server made of the same world.
#include "saved_world.hpp"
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
    for (const auto& loss : read->report.losses)
        require(loss.kind.find("DataVersion") == std::string::npos, anvil::loss_text(loss));
    require(read->report.forced_chunks.size() == 24, "forced areas");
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
