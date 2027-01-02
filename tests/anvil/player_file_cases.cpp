// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "../../src/gameplay/mount.hpp"
#include "../../src/gameplay/root_boat.hpp"
#include "nested_fixture.hpp"
#include "../../src/server/anvil_player_body.hpp"
#include "../../src/server/anvil_statistics.hpp"
#include <circuit/contracts/uuid_text.hpp>
#include <circuit/server/anvil.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <format>
#include <fstream>
#include <limits>
#include <utility>

namespace {
using namespace circuit::test;
using circuit::test::nested_fixture::Items;
namespace server = circuit::server;
namespace anvil = server::anvil;
namespace fixture = circuit::test::column_fixture;
namespace fs = std::filesystem;
namespace nbt = circuit::protocol::nbt;
using fixture::Tag;
using fixture::TagType;
constexpr circuit::entity::Uuid space{42, 9};
constexpr PlayerKey key{0xffee01122aa77665ULL, 0x99bb000011223344ULL};

anvil::ExportOptions output() {
    anvil::ExportOptions o;
    o.expected_entity_namespace = space;
    o.write_dimensions = true;
    o.players.emplace();
    return o;
}
anvil::ImportOptions input() {
    anvil::ImportOptions i;
    i.entity_namespace = space;
    i.read_dimensions = true;
    i.players.emplace();
    return i;
}

WorldDump home(const Items& items) {
    WorldDump state;
    state.entity_namespace = space;
    state.next_entity_id = 1;
    state.time = 42;
    state.level(DimensionId::overworld).chunks.push_back({.pos = {0, 0}});
    auto& p = state.players.emplace_back();
    p.player = key;
    p.xp_progress = .3116883f;
    p.xp_level = 23;
    p.xp_total = 8;
    p.xp_seed = -91;
    p.profile.score = -20;
    p.profile.warning_ticks = 158;
    p.profile.entered_nether = Vec3{10.5, -60., 2.5};
    p.profile.set_arrival({{0., -.0784000015258789, 0.}, 80, 4, 0});
    p.slots[43] = items.parse("iron_pickaxe[damage=22]");
    p.slots[5] = items.parse("iron_helmet[damage=17]");
    p.slots[6] = items.parse("iron_chestplate");
    p.slots[7] = items.parse("golden_leggings");
    p.slots[8] = items.parse("leather_boots");
    p.slots[45] = items.parse("torch");
    p.slots[45].count = 32;
    p.slots[9] = items.parse("oak_log");
    p.slots[9].count = 7;
    p.slots[35] = items.parse("smooth_stone");
    p.slots[35].count = 31;
    p.ender[26] = items.parse("golden_apple");
    p.ender[26].count = 8;
    p.ender[0] = items.parse("diamond_sword[damage=9]");
    if (items.bundle.protocol == 772) {
        p.extra_equipment[0] = items.parse("stone");
        p.extra_equipment[0].count = 2;
        p.extra_equipment[1] = items.parse("saddle");
        p.profile.contact = {{99, 33}, {99, 33}, 6, 94};
    }
    KnowledgeData data;
    data.settings[4] = true;
    data.recipes["minecraft:oak_planks"] = true;
    p.knowledge = Knowledge::make(data).value();
    auto& a = p.avatar.emplace();
    a.position = {16.5, 78., 81.5};
    a.dimension = DimensionId::the_nether;
    a.on_ground = true;
    a.yaw = 90.f;
    a.pitch = 12.f;
    a.fall_distance = .125;
    a.game_mode = 0;
    a.held = 7;
    a.exhaustion = 2.25f;
    a.food = 12;
    a.food_timer = 9;
    a.living.health = 15.f;
    a.living.air = 268;
    a.living.fire_ticks = -20;
    a.living.effects.push_back({effects::id("speed").value(), {{2, 1989}, {1, 5989}}});
    a.living.effects.push_back({effects::id("invisibility").value(), {{1, 195, false, false, false}}});
    a.living.effects.push_back({effects::id("absorption").value(), {{0, 235, false, false, false}}});
    a.living.absorption = 4.f;
    a.last_death = DeathLocation{DimensionId::overworld, {8, -60, 2}};
    a.respawn = RespawnPoint{DimensionId::the_nether, {27, 78, 33}, -90.f, true};
    return state;
}

Tag read(const fs::path& path) {
    std::array<std::byte, 65536> raw{};
    auto stream = gzopen(path.c_str(), "rb");
    require(stream != nullptr, "open player archive");
    const int n = gzread(stream, raw.data(), raw.size());
    require(gzclose(stream) == Z_OK && n > 0, "read player archive");
    circuit::protocol::Reader r(std::span<const std::byte>{raw}.first(static_cast<std::size_t>(n)));
    std::string name;
    auto tag = nbt::read_named(r, name);
    require(tag && name.empty() && !r.remaining(), "one complete unnamed root");
    return std::move(*tag);
}

void replace(const fs::path& path, const Tag& value) {
    circuit::protocol::Writer w;
    nbt::write_named(w, "", value);
    auto stream = gzopen(path.c_str(), "wb");
    require(stream != nullptr, "create player archive");
    const int n = gzwrite(stream, w.bytes().data(), static_cast<unsigned>(w.bytes().size()));
    require(gzclose(stream) == Z_OK && n == static_cast<int>(w.bytes().size()), "replace archive");
}

CIRCUIT_TEST("Anvil statistics use the player identity and exact versioned registries") {
    using enum circuit::contracts::StatisticKind;
    using anvil::players::read_statistics;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Items items(game);
        const auto& bundle = items.bundle;
        const auto file = [&](std::string_view data) {
            return std::string(R"({"stats":{)") + std::string(data) +
                   R"(},"DataVersion":)" + std::to_string(bundle.data_version) + "}";
        };
        const auto values = read_statistics(file(
            R"("minecraft:crafted":{"minecraft:iron_ingot":7,"minecraft:air":0},)"
            R"("minecraft:used":{"minecraft:trident":1},"minecraft:mined":{"minecraft:stone":17},)"
            R"("minecraft:killed_by":{"minecraft:player":3},"minecraft:custom":{"minecraft:jump":-2147483648})"),
            bundle);
        require(values && values->group(crafted).at("minecraft:air") == 0 && values->size() == 6 &&
                values->get(custom, "minecraft:jump") == INT32_MIN, "keep zero and signed values");
        const auto text = anvil::players::write_statistics(*values, bundle).value();
        require(read_statistics(text, bundle) == *values, "portable integer representation");
        for (auto bad : {R"("minecraft:custom":{"minecraft:jump":1e0})",
                         R"("minecraft:custom":{"minecraft:jump":1.000000000000001})",
                         R"("minecraft:custom":{"minecraft:jump":2147483648})",
                         R"("minecraft:custom":{"minecraft:jump":1,"minecraft:jump":2})",
                         R"("minecraft:custom":{},"minecraft:custom":{})",
                         R"("minecraft:custom":{"minecraft:stone":0})",
                         R"("minecraft:mined":{"minecraft:trident":1})",
                         R"("minecraft:killed_by":{"minecraft:diamond_sword":2})",
                         R"("mod:stat":{})"})
            require(!read_statistics(file(bad), bundle), bad);
        require(!read_statistics(R"({"stats":{},"DataVersion":1})", bundle) &&
                read_statistics(file(R"("minecraft:custom":{"minecraft:happy_ghast_one_cm":0})"), bundle)
                    .has_value() == (bundle.protocol == 772), "version-specific custom records");
        auto state = home(items);
        state.players.front().statistics = *values;
        fixture::Directory temp;
        const auto target = temp.root / "saved";
        const auto stem = uuid_text(key.hi, key.lo);
        anvil::export_world(state, bundle, target, output()).value();
        const auto path = target / "stats" / (stem + ".json");
        require(fs::is_regular_file(path) &&
                anvil::import_world(target, bundle, input()).value().state.players == state.players,
                "separate statistics file survives cold restart");
        fs::copy_file(path, target / "stats" / (uuid_text(20, 21) + ".json"));
        require(!anvil::import_world(target, bundle, input()), "no statistics for unknown identities");
        require(state.players.front().statistics.set(bundle.protocol, mined, "minecraft:trident", 1),
                "well-formed key in the wrong registry");
        const auto failed = temp.root / "failed";
        require(!anvil::export_world(state, bundle, failed, output()) && !fs::exists(failed),
                "preflight aborts before publication");
    }
}

CIRCUIT_TEST("an extra statistic category leaves all built-in categories readable under substitution") {
    using anvil::players::read_statistics;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(game);
        const auto& bundle = items.bundle;
        std::string text = R"({"stats":{"pack:other":{"pack:foo":3})";
        for (auto name : circuit::contracts::statistic_names(bundle.protocol).kinds) {
            text += ",\"" + std::string(name) + "\":";
            text += name == "minecraft:custom" ? R"({"minecraft:play_time":433})" : "{}";
        }
        text += R"(},"DataVersion":)" + std::to_string(bundle.data_version) + "}";
        require(!read_statistics(text, bundle), "an unknown category still fails strict import");
        std::vector<std::string> omitted;
        const auto stats = read_statistics(text, bundle, &omitted);
        require(stats && stats->get(circuit::contracts::StatisticKind::custom, "minecraft:play_time") == 433 &&
                omitted.size() == 1 && omitted.front().contains("pack:other"), "only the extra category was lost");
    }
}

CIRCUIT_TEST("substituting unknown statistics keeps the player's other counters and explicit zeros") {
    using enum circuit::contracts::StatisticKind;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(game);
        const auto& bundle = items.bundle;
        fixture::Directory temp;
        const auto target = temp.root / "saved";
        anvil::export_world(home(items), bundle, target, output()).value();
        const auto file = target / "stats" / (uuid_text(key.hi, key.lo) + ".json");
        std::ofstream(file) << R"({"stats":{"minecraft:custom":{"minecraft:play_time":433,)"
                               R"("minecraft:happy_ghast_one_cm":12,"minecraft:unknown":1,"minecraft:deaths":0},)"
                               R"("minecraft:used":{"minecraft:map":1},"pack:unknown":{"pack:foo":5}},"DataVersion":)"
                            << bundle.data_version << "}";
        require(!anvil::import_world(target, bundle, input()), "unknown counters need explicit substitution");
        auto options = input();
        options.unsupported = anvil::Unsupported::substitute;
        const auto result = anvil::import_world(target, bundle, options).value();
        const auto& stats = result.state.players.at(0).statistics;
        const bool modern = bundle.protocol == 772;
        require(stats.get(custom, "minecraft:play_time") == 433 && stats.group(custom).at("minecraft:deaths") == 0 &&
                stats.get(used, "minecraft:map") == 1 && stats.get(custom, "minecraft:happy_ghast_one_cm") == (modern ? 12 : 0),
                "only registered counters survive");
        require(result.report.losses.size() == (modern ? 2u : 3u) &&
                std::ranges::any_of(result.report.losses, [](const auto& l) { return l.detail.contains("minecraft:unknown"); }) &&
                std::ranges::any_of(result.report.losses, [](const auto& l) { return l.detail.contains("pack:unknown"); }),
                "name each missing counter and category");
        const auto copy = temp.root / "copy";
        anvil::export_world(result.state, bundle, copy, output()).value();
        require(anvil::import_world(copy, bundle, input()).value().state.players == result.state.players,
                "the repaired files load strictly");
    }
}

CIRCUIT_TEST("single riders keep one private pig, horse or camel across Anvil and native recovery") {
    namespace mount = circuit::gameplay::detail::mounts;
    namespace boats = circuit::gameplay::detail::boats;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : {EntityKind::horse, EntityKind::camel, EntityKind::pig, EntityKind::strider,
            EntityKind::donkey, EntityKind::mule, EntityKind::skeleton_horse,
            EntityKind::zombie_horse, EntityKind::llama, EntityKind::trader_llama}) {
        Items items(game);
        auto state = home(items);
        auto& p = state.players.front();
        auto& e = p.saved_boat.emplace_back(kind);
        e.assign_spawn_id({1});
        e.uuid = {32, 19};
        e.seeded = true;
        e.position = {16.5, 77., 81.5};
        e.on_ground = true;
        if (kind == EntityKind::pig) {
            // Farm animals exist in the Overworld only.
            p.avatar->dimension = DimensionId::overworld;
            p.profile.entered_nether.reset();
            e.animal().no_gravity = e.animal().timers.no_ai = true;
            auto& ride = e.animal().pig.edit();
            ride.rider = key;
            ride.silent = true;
            ride.saddle = items.parse("saddle");
            ride.drop = items.bundle.protocol == 772 ? 2.f : 0.f;
            ride.boost = ride.remaining = 400;
        } else {
            auto& a = e.mob().edit_equipped();
            a.riders[0] = key;
            if (kind == EntityKind::strider) {
                a.shivering = true;
                a.boost = a.remaining = 410;
                a.profile.attributes.push_back(GearAttribute::speed);
            } else {
                auto& h = std::get<MountData>(a.profile.data);
                h.tame = true;
                if (kind == EntityKind::horse) {
                    h.owner = key;
                    h.variant = 0x301;
                    a.profile.at(GearSlot::body) = items.parse("iron_horse_armor");
                    a.profile.drop[6] = 2.f;
                } else if (kind == EntityKind::camel) h.last_pose = -10;
                else if (pack_kind(kind)) {
                    h.owner = key;
                    if (llama_kind(kind)) {
                        h.strength = 2;
                        a.profile.at(GearSlot::body) = items.parse("blue_carpet");
                        a.profile.drop[6] = 2.f;
                    }
                    a.profile.inventory.resize(3 * h.columns());
                    a.profile.inventory.back() = items.parse("stone");
                }
            }
            if (!llama_kind(kind)) {
                a.profile.at(GearSlot::saddle) = items.parse("saddle");
                if (items.bundle.protocol == 772) a.profile.drop[7] = 2.f;
            }
        }
        p.avatar->position = mount::seat(e);
        p.avatar->fall_distance = 0;
        p.avatar->on_ground = false;
        fixture::Directory temp;
        const auto target = temp.root / "mounted";
        const auto report = anvil::export_world(state, items.bundle, target, output());
        require(report && report->players == 1, report ? "one rider" : report.error());
        const auto player = read(target / "playerdata" / (uuid_text(key.hi, key.lo) + ".dat"));
        const auto* root = player.find("RootVehicle");
        require(root && root->find("Attach") && root->find("Entity") &&
                root->find("Entity")->find("id")->text() == entity_kind_name(kind), "named private vehicle");
        auto restored = anvil::import_world(target, items.bundle, input());
        require(restored && restored->state.players.size() == 1 &&
                std::as_const(restored->state).level(p.avatar->dimension).entities.empty(),
                restored ? "no duplicate in entity region" : restored.error());
        auto& owner = restored->state.players.front();
        require(boats::valid_parked(owner) && owner.saved_boat.size() == 1 &&
                owner.saved_boat.front().uuid == e.uuid && owner.saved_boat.front().kind == kind &&
                mount::equipped(owner.saved_boat.front(), 0) == mount::equipped(e, 0) &&
                mount::equipped(owner.saved_boat.front(), 1) == mount::equipped(e, 1), "link and both slots survive");
        if (kind == EntityKind::pig) {
            const auto& pig = owner.saved_boat.front().animal().pig.read();
            require(pig.silent && !pig.boost && !pig.remaining && pig.drop == e.animal().pig.read().drop,
                    "region load keeps the drop chance and resets the transient boost");
        }
        if (pack_kind(kind))
            require(owner.saved_boat.front().mob().equipped().profile.inventory ==
                    e.mob().equipped().profile.inventory, "retain the final occupied slot and every preceding gap");
        if (kind == EntityKind::strider) {
            const auto& live = owner.saved_boat.front().mob().equipped();
            const auto& data = *root->find("Entity");
            require(!live.boost && !live.remaining && !live.shivering && live.profile == e.mob().equipped().profile,
                    "retain the saddle and speed base, recompute warmth after loading");
            require(!data.find("SaddleItem") && (items.bundle.protocol == 769 ?
                data.find("Saddle") && data.find("Saddle")->integer() == 1 && !data.find("equipment") :
                !data.find("Saddle") && data.find("equipment") && data.find("equipment")->find("saddle")),
                "strider saddle representation");
        }
        const circuit::storage::Checkpoint cp{game, std::string(portal_rules), 77, restored->state, {}};
        require(circuit::storage::decode_checkpoint(circuit::storage::encode_checkpoint(cp)) == cp,
                "cold root retains mount and rider");
        auto next = std::uint64_t{91};
        const auto group = boats::resume_root(std::exchange(owner.saved_boat, {}), next, items.bundle);
        require(group.size() == 1 && next == 92 && group.front().id.value == 91 && !owner.avatar->vehicle.value &&
                mount::passengers(group.front())[0] == key, "resume under fresh id, linked once it is in the world");
    }
}
CIRCUIT_TEST("custom player locator settings survive Anvil and checkpoint recovery with raw range bases") {
    Items items("java-1.21.8");
    auto state = home(items);
    auto& locator = state.players.front().avatar->locator.edit();
    locator.icon = {"demo:purple", -11222274};
    locator.receive = -10.;
    locator.transmit = 100000000.;
    require(locator.receiving() == 0. && locator.sending(true) == 60000000., "effective values clamp separately");
    fixture::Directory temp;
    const auto target = temp.root / "saved";
    const auto report = anvil::export_world(state, items.bundle, target, output());
    require(report && report->players == 1, report ? "one player" : report.error());
    const auto player = read(target / "playerdata" / (uuid_text(key.hi, key.lo) + ".dat"));
    const auto* icon = player.find("locator_bar_icon");
    require(icon && icon->find("color") && icon->find("color")->integer() == -11222274 &&
            icon->find("style") && icon->find("style")->text() == "demo:purple", "signed color and custom style");
    auto restored = anvil::import_world(target, items.bundle, input());
    require(restored && restored->state.players == state.players, restored ? "player settings" : restored.error());
    const circuit::storage::Checkpoint c{"java-1.21.8", std::string(portal_rules), 77, restored->state, {}};
    require(circuit::storage::decode_checkpoint(circuit::storage::encode_checkpoint(c)) == c,
            "checkpoint retains icon and both unclamped base values");
    const auto hash = circuit::gameplay::digest(state);
    restored->state.players.front().avatar->locator.edit().icon.color.reset();
    require(circuit::gameplay::digest(state) == hash && circuit::gameplay::digest(restored->state) != hash,
            "marker changes affect the digest independently");
}

CIRCUIT_TEST("Anvil player files round trip held, armor and ender slots with typed cold state on both releases") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Items items(game);
        auto state = home(items);
        fixture::Directory temp;
        const auto target = temp.root / "saved";
        const auto stem = uuid_text(key.hi, key.lo);
        const auto report = anvil::export_world(state, items.bundle, target, output());
        require(report && report->players == 1, report ? "one player" : report.error());
        const auto file = target / "playerdata" / (stem + ".dat");
        require(fs::is_regular_file(file) && fs::is_regular_file(target / "advancements" / (stem + ".json")),
                "identity names both files");
        const auto player = read(file);
        const auto& stacks = player.find("Inventory")->items();
        require(player.find("EnderItems")->items().size() == 2 && player.find("SelectedItemSlot")->integer() == 7 &&
                player.find("recipeBook")->find("toBeDisplayed")->items().size() == 1,
                "independent ender and carried lists, selected slot and highlighted recipe");
        if (items.bundle.protocol == 769) {
            require(stacks.size() == 8 && stacks.back().find("Slot")->integer() == -106 &&
                    !player.find("equipment") && player.find("SpawnY")->integer() == 78 &&
                    player.find("FallDistance")->type() == TagType::float_ && player.find("enteredNetherPosition"),
                    "769 inventory indices and dimension fields");
        } else {
            const auto* gear = player.find("equipment");
            require(stacks.size() == 3 && gear && gear->keys().size() == 7 &&
                    gear->find("offhand")->find("count")->integer() == 32 && gear->find("body")->find("count")->integer() == 2 &&
                    player.find("respawn")->find("angle")->real() == -90. && player.find("entered_nether_pos") &&
                    player.find("fall_distance")->type() == TagType::double_, "772 separate equipment and compact spawn");
        }
        fs::copy_file(file, file.string() + "_old");
        const auto restored = anvil::import_world(target, items.bundle, input());
        require(restored && restored->report.players == 1 && restored->state.players == state.players,
                restored ? "one complete offline player" : restored.error());
        for (const auto& level : restored->state.levels) require(level.presences.empty(), "import never logs in a player");
        const circuit::storage::Checkpoint c{game, std::string(portal_rules), 77, restored->state, {}};
        require(circuit::storage::decode_checkpoint(circuit::storage::encode_checkpoint(c)) == c,
                "native cold restart keeps experience, equipment, body and knowledge");
        auto legacy = input();
        legacy.players.reset();
        require(anvil::import_world(target, items.bundle, legacy).value().state.players.empty(), "low-level opt-in");
    }
}

// In both recorded worlds 83450b92 holds a filled map in slot zero.
CIRCUIT_TEST("holding a map adds no attack attributes to the player file") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(game);
        auto state = home(items);
        auto& p = state.players.front();
        const auto has = [](const Tag& body, std::string_view attribute) {
            return std::ranges::any_of(body.find("attributes")->items(), [&](const auto& field) {
                return field.find("id")->text() == attribute;
            });
        };
        const auto pick = anvil::players::write_body(p, items.bundle).value();
        require(has(pick, "minecraft:attack_damage") && has(pick, "minecraft:attack_speed"), "iron pickaxe");
        p.avatar->held = 0;
        p.slots[hotbar_first] = items.parse("filled_map");
        const auto map = anvil::players::write_body(p, items.bundle).value();
        require(!has(map, "minecraft:attack_damage") && !has(map, "minecraft:attack_speed"), "filled map");
        auto& life = p.avatar->living;
        life.effects = {{effects::id("strength").value(), {{0, 30}}}};
        life.absorption = 0;
        const auto strong = anvil::players::write_body(p, items.bundle).value();
        require(has(strong, "minecraft:attack_damage") && !has(strong, "minecraft:attack_speed") &&
                anvil::players::read_body(strong, items.bundle).value().avatar->living.effects == life.effects,
                "an active effect still supplies its own attribute");
    }
}

// Copying makes such stacks, and both official servers load them again
// (tools/probe items/stack_ownership).
CIRCUIT_TEST("Anvil player files keep copied maps above the stack limit the map carries") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(game);
        auto state = home(items);
        auto& copies = state.players.front().slots[40];
        copies = items.parse("filled_map[max_stack_size=2]");
        copies.count = 3;
        fixture::Directory temp;
        const auto target = temp.root / "copies";
        const auto report = anvil::export_world(state, items.bundle, target, output());
        require(report && report->players == 1, report ? "one player" : report.error());
        const auto restored = anvil::import_world(target, items.bundle, input());
        require(restored && restored->state.players == state.players, restored ? "all three maps" : restored.error());
    }
}

CIRCUIT_TEST("Anvil Data.Player has a single explicit local identity and independent guest files") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(game);
        auto state = home(items);
        require(state.players.front().statistics.set(items.bundle.protocol,
                    circuit::contracts::StatisticKind::custom, "minecraft:play_time", 364),
                "the embedded host has its own statistics file");
        constexpr PlayerKey guest{12, 5};
        auto& other = state.players.emplace_back();
        other.player = guest;
        other.avatar.emplace().position = {.5, 60., .5};
        other.slots[13] = items.parse("carrot");
        other.profile.score = 8;
        canonicalize(state);
        fixture::Directory temp;
        const auto target = temp.root / "solo";
        const auto file = target / "level.dat";
        const auto stem = uuid_text(key.hi, key.lo);
        auto out = output();
        out.players->local_player = key;
        auto in = input();
        in.players->local_player = key;
        const auto saved = anvil::export_world(state, items.bundle, target, out);
        require(saved && saved->players == 2, saved ? "one guest and one host" : saved.error());
        const auto host = target / "playerdata" / (stem + ".dat");
        const auto visitor = target / "playerdata" / (uuid_text(guest.hi, guest.lo) + ".dat");
        require(!fs::exists(host) && fs::exists(visitor) && fs::is_regular_file(target / "advancements" / (stem + ".json")),
                "only the guest has a standalone player record");
        auto level = read(file);
        auto data = *level.find("Data");
        const auto local = *data.find("Player");
        require(!local.find("DataVersion") && local.find("UUID") && local.find("recipeBook"), "nested record");
        require(!anvil::import_world(target, items.bundle, input()), "a local mapping is mandatory");
        const auto restored = anvil::import_world(target, items.bundle, in);
        require(restored && restored->state.players == state.players, restored ? "two distinct inventories" : restored.error());
        auto wrong = in;
        wrong.players->local_player = PlayerKey{2, 2};
        require(!anvil::import_world(target, items.bundle, wrong), "no implicit UUID remap");
        wrong = in;
        wrong.players->max_players = 1;
        require(!anvil::import_world(target, items.bundle, wrong), "the host consumes a player slot");
        auto anonymous = Tag::compound();
        for (const auto& name : local.keys())
            if (name != "UUID") anonymous.set(name, *local.find(name));
        data.set("Player", anonymous);
        level.set("Data", data);
        replace(file, level);
        require(anvil::import_world(target, items.bundle, in).value().state.players == state.players,
                "only the configured key can supply an absent UUID");
        fs::copy_file(visitor, host);
        const auto conflict = anvil::import_world(target, items.bundle, in);
        require(conflict && conflict->state.players == state.players && conflict->report.losses.empty() &&
                    std::ranges::any_of(conflict->report.notes, [](const auto& n) { return n.contains("level.dat holds the copy in use"); }) &&
                    read(host) == read(visitor),
                "the host is read from level.dat, and its file is not modified");
        out.players->local_player = PlayerKey{2, 2};
        require(!anvil::export_world(state, items.bundle, temp.root / "unknown", out) &&
                !fs::exists(temp.root / "unknown"), "an unknown local player aborts the entire conversion");
    }
}

CIRCUIT_TEST("the embedded host counts once and a wrong local UUID stops substitution") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(game);
        const auto state = home(items);
        fixture::Directory temp;
        const auto world = temp.root / "solo";
        auto out = output();
        out.players->local_player = key;
        anvil::export_world(state, items.bundle, world, out).value();
        auto in = input();
        in.unsupported = anvil::Unsupported::substitute;
        in.players->local_player = PlayerKey{2, 2};
        const auto wrong = anvil::import_world(world, items.bundle, in);
        require(!wrong && wrong.error().contains("Data.Player UUID"), "a mapping error cannot discard the host");

        const auto copy = world / "playerdata" / (uuid_text(key.hi, key.lo) + ".dat_old");
        auto older = *read(world / "level.dat").find("Data")->find("Player");
        older.set("DataVersion", Tag::int_(items.bundle.data_version));
        older.set("Score", Tag::int_(0));
        replace(copy, older);
        in.players->local_player = key;
        in.players->max_players = 1;
        const auto result = anvil::import_world(world, items.bundle, in).value();
        require(result.state.players == state.players && result.report.losses.empty() &&
                std::ranges::any_of(result.report.notes, [](const auto& n) { return n.contains(".dat_old"); }),
                "the embedded player owns the only slot and the report names the actual backup");
    }
}

CIRCUIT_TEST("Anvil player files name malformed input under substitution and never publish partial output") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(game);
        auto state = home(items);
        fixture::Directory temp;
        const auto target = temp.root / "saved";
        anvil::export_world(state, items.bundle, target, output()).value();
        const auto stem = uuid_text(key.hi, key.lo);
        const auto file = target / "playerdata" / (stem + ".dat");
        const auto original = read(file);
        auto opts = input();
        opts.unsupported = anvil::Unsupported::substitute;
        const auto decline = [&](Tag value, std::string_view why) {
            replace(file, value);
            const auto read = anvil::import_world(target, items.bundle, opts);
            require(read && read->state.players.empty() && fixture::names(read->report, "player " + stem, "player"), why);
            require(!anvil::import_world(target, items.bundle, input()), "the default imports nothing");
        };
        auto bad = original;
        bad.set("UUID", Tag::int_array({0, 1, 2, 3}));
        decline(bad, "mismatched UUID");
        bad = original;
        bad.set("DataVersion", Tag::int_(0));
        decline(bad, "wrong release");
        bad = original;
        bad.set("Health", Tag::float_(std::numeric_limits<float>::infinity()));
        decline(bad, "nonfinite health");
        bad = original;
        bad.set("RootVehicle", Tag::compound());
        replace(file, bad);
        const auto walking = anvil::import_world(target, items.bundle, opts);
        require(walking && walking->state.players.size() == 1 && walking->state.players[0].saved_boat.empty() &&
                walking->report.unsupported.at("vehicle of a player") == 1, "a named vehicle and its player on foot");
        bad = original;
        auto stacks = *original.find("Inventory");
        auto duplicate = stacks.items().front();
        stacks.push(std::move(duplicate));
        bad.set("Inventory", stacks);
        decline(bad, "duplicate inventory slot");
        bad = original;
        bad.set("attributes", Tag::list(TagType::compound));
        decline(bad, "missing permanent effect modifiers");
        replace(file, original);
        opts.players->max_total_bytes = 10;
        require(!anvil::import_world(target, items.bundle, opts), "aggregate byte limit");
        opts = input();
        opts.players->max_players = 0;
        require(!anvil::import_world(target, items.bundle, opts), "account limit");
        opts = input();
        { std::ofstream trailing(file, std::ios::binary | std::ios::app); trailing.put('x'); }
        require(!anvil::import_world(target, items.bundle, opts), "no hidden second stream");
        fs::remove(file);
        require(!anvil::import_world(target, items.bundle, opts), "unpaired advancement record");
        state.players.front().cursor = items.parse("torch");
        const auto failure = temp.root / "partial";
        require(!anvil::export_world(state, items.bundle, failure, output()) &&
                !fs::exists(failure) && !fs::exists(failure.string() + ".partial"), "uncommitted stack blocks conversion");
    }
}

CIRCUIT_TEST("the bases and free modifiers of a player survive import and export") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(game);
        fixture::Directory temp;
        const auto world = temp.root / "world";
        auto state = home(items);
        auto& living = state.players.front().avatar->living;
        living.effects.clear();
        living.absorption = 0;
        anvil::export_world(state, items.bundle, world, output()).value();
        const auto file = world / "playerdata" / (uuid_text(key.hi, key.lo) + ".dat");
        auto body = read(file);
        auto attributes = Tag::list(TagType::compound);
        for (auto field : body.find("attributes")->items()) {
            if (field.find("id")->text() == "minecraft:movement_speed") {
                auto change = Tag::compound(), changes = Tag::list(TagType::compound);
                change.set("id", Tag::string("ev:x"));
                change.set("operation", Tag::string("add_value"));
                change.set("amount", Tag::double_(.1));
                changes.push(std::move(change));
                field.set("modifiers", std::move(changes));
            }
            attributes.push(std::move(field));
        }
        attributes.push([] {
            auto field = Tag::compound();
            field.set("id", Tag::string("minecraft:max_health"));
            field.set("base", Tag::double_(30));
            return field;
        }());
        body.set("attributes", std::move(attributes));
        body.set("Health", Tag::float_(44)); // more than it allows
        replace(file, body);
        const auto read_back = anvil::import_world(world, items.bundle, input()).value();
        require(read_back.report.losses.empty(), "nothing is lost");
        const auto& kept = read_back.state.players.front().avatar->living;
        using Key = circuit::contracts::AttributeKey;
        const auto* speed = kept.attributes.find(Key::movement_speed);
        const auto* health = kept.attributes.find(Key::max_health);
        require(kept.attributes.entries().size() == 2 && speed && !speed->base && speed->modifiers.size() == 1 &&
                speed->modifiers[0].id == "ev:x" && speed->modifiers[0].amount == .1 && health && health->base == 30. &&
                health->modifiers.empty() && kept.health == 30, "a modifier, a base and the health that it allows");
        const auto second = temp.root / "second";
        anvil::export_world(read_back.state, items.bundle, second, output()).value();
        const auto again = anvil::import_world(second, items.bundle, input()).value();
        require(again.state.players == read_back.state.players, "written as read");
    }
}

CIRCUIT_TEST("player byte limits stop substitution and charge shared progress once during backup recovery") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const Items items(game);
        fixture::Directory temp;
        const auto world = temp.root / "world";
        const auto state = home(items);
        anvil::export_world(state, items.bundle, world, output()).value();
        const auto stem = uuid_text(key.hi, key.lo);
        const auto file = world / "playerdata" / (stem + ".dat");
        const auto progress = fs::file_size(world / "advancements" / (stem + ".json"));
        const auto stats = fs::file_size(world / "stats" / (stem + ".json"));
        auto body = read(file);
        circuit::protocol::Writer bytes;
        nbt::write_named(bytes, "", body);
        const auto size = bytes.bytes().size();
        require(fs::file_size(file) < size, "the archive fits before decompression");
        auto options = input();
        options.unsupported = anvil::Unsupported::substitute;
        for (const auto limit : {size - 1, size + progress - 1, size + progress + stats - 1}) {
            options.players->max_total_bytes = limit;
            require(!anvil::import_world(world, items.bundle, options), "a byte short in each of the three files");
        }
        options.players->max_total_bytes = size + progress + stats;
        require(anvil::import_world(world, items.bundle, options).value().state.players == state.players,
                "the exact decoded total fits");
        fs::copy_file(file, file.string() + "_old");
        body.set("UUID", Tag::int_array({0, 1, 2, 3}));
        replace(file, body);
        options.players->max_total_bytes += size;
        const auto recovered = anvil::import_world(world, items.bundle, options).value();
        require(recovered.state.players == state.players && recovered.report.losses.size() == 1 &&
                recovered.report.losses.front().kind == "newest save of a player", "two bodies, one progress file");

        // A complete body followed by a bad trailer has already spent its bytes.
        for (const bool trailing : {true, false}) {
            fs::copy_file(file.string() + "_old", file, fs::copy_options::overwrite_existing);
            if (trailing) std::ofstream(file, std::ios::binary | std::ios::app).put('x');
            else {
                // The stored uncompressed size is below 16 MiB. Spoil its high byte.
                std::fstream archive(file, std::ios::binary | std::ios::in | std::ios::out);
                archive.seekp(-1, std::ios::end).put('\x01');
                require(archive.good(), "damage the gzip trailer");
            }
            const auto backup = anvil::import_world(world, items.bundle, options).value();
            require(backup.state.players == state.players && backup.report.losses.size() == 1,
                    "the exact budget covers both decoded bodies");
            --options.players->max_total_bytes;
            require(!anvil::import_world(world, items.bundle, options), "the damaged archive also counts");
            ++options.players->max_total_bytes;
        }
    }
}

CIRCUIT_TEST("a parrot on a shoulder keeps its name, locator settings and portal cooldown") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (const bool visible : {false, true}) {
        const Items items(game);
        auto state = home(items);
        auto& p = state.players.front();
        auto label = Tag::compound();
        label.set("color", Tag::string("green"));
        label.set("text", Tag::string("Polly"));
        circuit::protocol::Writer text;
        nbt::write_network(text, label);
        const auto name = ComponentPatch::make(items.bundle.protocol, {{5, text.take()}}, {}, {});
        for (const unsigned side : {1u, 2u}) {
            auto& bird = p.shoulders.emplace_back(EntityKind::parrot);
            p.shoulder_mask |= side;
            bird.assign_spawn_id({side});
            bird.uuid = {41, 90 + side};
            bird.position = p.avatar->position;
            bird.mob().edit_equipped().profile.attributes = {GearAttribute::speed};
            wildlife::as<wildlife::Parrot>(bird.mob().edit_equipped().profile).owner = key;
            if (side == 1) continue;
            require(bird.set_animal_name(name, visible), "a name tag");
            bird.gateway_wait = 7;
            if (items.bundle.protocol == 772) bird.locator.edit().icon = {"demo:purple", 255};
        }
        fixture::Directory temp;
        const auto target = temp.root / "perched";
        const auto written = anvil::export_world(state, items.bundle, target, output());
        require(written.has_value(), written ? "" : written.error());
        const auto file = read(target / "playerdata" / (uuid_text(key.hi, key.lo) + ".dat"));
        require(file.find("ShoulderEntityRight")->find("CustomName") && !file.find("ShoulderEntityLeft")->find("CustomName"), "one has a name");
        const auto restored = anvil::import_world(target, items.bundle, input());
        require(restored.has_value(), restored ? "" : restored.error());
        const auto& back = restored->state.players.front();
        require(back.shoulder_mask == 3 && back.shoulders[0].animal_name().empty(), "both birds");
        const auto& bird = back.shoulders[1];
        require(bird.animal_name() == name && bird.animal_name_visible() == visible, "its name");
        require(bird.gateway_wait == 7 && bird.locator.read() == p.shoulders[1].locator.read(), "and the rest beside its species");
    }
}

// The probe storage/vehicle_return: the file lists the creature alone, and the
// player who comes back sits in front of it, whoever boarded first.
CIRCUIT_TEST("a player who left in a shared boat steers it after an import") {
    namespace boats = circuit::gameplay::detail::boats;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (const bool creature_first : {false, true}) {
        const Items items(game);
        auto state = home(items);
        auto& p = state.players.front();
        auto& hull = p.saved_boat.emplace_back(EntityKind::boat);
        hull.assign_spawn_id({1});
        hull.uuid = {32, 20};
        hull.position = {16.5, 77., 81.5};
        auto& cow = p.saved_boat.emplace_back(EntityKind::cow);
        cow.assign_spawn_id({2});
        cow.uuid = {32, 21};
        cow.position = {16.5, 77.1875, 81.5};
        cow.animal().no_gravity = cow.animal().timers.no_ai = true;
        auto& seats = p.saved_boat.front().boat().ride.edit().seats;
        seats[creature_first ? 0 : 1].creature = {2};
        seats[creature_first ? 1 : 0].player = key;
        p.avatar->dimension = DimensionId::overworld;
        p.profile.entered_nether.reset();
        p.avatar->position = boats::player_seat(p.saved_boat.front());
        p.avatar->fall_distance = 0;
        p.avatar->on_ground = false;
        for (const auto& e : p.saved_boat)
            require(!circuit::gameplay::entity_payload_fault(e), std::format("a sound {}", entity_kind_name(e.kind)));
        require(boats::valid_parked(p), "a boat that a player left in");
        fixture::Directory temp;
        const auto target = temp.root / "shared";
        const auto written = anvil::export_world(state, items.bundle, target, output());
        require(written.has_value(), written ? "" : written.error());
        const auto restored = anvil::import_world(target, items.bundle, input());
        require(restored.has_value(), restored ? "" : restored.error());
        const auto& owner = restored->state.players.front();
        require(owner.saved_boat.size() == 2 && boats::valid_parked(owner), "both bodies");
        const auto& back = owner.saved_boat.front().boat().ride.read().seats;
        require(back[0].player == key && back[1].creature == owner.saved_boat[1].id, "the player in front");
    }
}
} // namespace
