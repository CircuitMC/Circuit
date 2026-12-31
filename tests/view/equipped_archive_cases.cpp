// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "../support/density_pack.hpp"
#include "../../src/server/density_preset.hpp"
#include "../../src/server/anvil_equipped.hpp"
#include "../../src/server/server_data.hpp"
#include "../../src/gameplay/patrol_captain.hpp"
#include "../../src/gameplay/zombie_loot.hpp"
#include "../../src/server/anvil_undead.hpp"
#include "../../src/server/settlement_resident.hpp"
#include "../../src/server/settlement_catalog.hpp"
#include "../../src/data/structure_archive.hpp"
#include "../../src/server/structure_assembly.hpp"
#include "../../src/server/structure_json.hpp"
#include "../../src/server/structure_resource.hpp"
#include <circuit/gameplay/actor_items.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/structure_layout.hpp>
#include <format>

namespace circuit::test {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
namespace gear = server::anvil::equipped;

gear::Stacks simple_gear() {
    return {
        [](const Tag& t) -> std::optional<ItemStack> {
            const auto* name = t.find("id");
            const auto* count = t.find("count");
            if (!name || !count || count->integer() <= 0 || count->integer() > 64) return {};
            const auto id = items::by_name(name->text());
            if (!id) return {};
            return ItemStack{*id, static_cast<std::uint8_t>(count->integer())};
        },
        [](const ItemStack& item) -> std::optional<Tag> {
            const auto* entry = items::info(item.item);
            if (!entry) return {};
            auto t = Tag::compound();
            t.set("id", Tag::string(std::string(entry->name)));
            t.set("count", Tag::int_(item.count));
            return t;
        }, {}, {}
    };
}

void round_trip_equipment(const VersionBundle& version, Entity e) {
    const auto stacks = simple_gear();
    e.assign_spawn_id({3});
    e.uuid = {4, 87};
    auto root = Tag::compound();
    root.set("id", Tag::string(std::string(entity_kind_name(e.kind))));
    root.set("UUID", Tag::int_array({0, 4, 0, 87}));
    root.set("OnGround", Tag::boolean(e.on_ground));
    if (version.protocol == 769) root.set("FallDistance", Tag::float_(0));
    else root.set("fall_distance", Tag::double_(0));
    for (const auto& [key, point] : {std::pair{"Pos", e.position}, std::pair{"Motion", e.velocity}}) {
        auto& coords = root.set(key, Tag::list(TagType::double_));
        for (double x : {point.x, point.y, point.z}) coords.push(Tag::double_(x));
    }
    constexpr auto dim = DimensionId::overworld;
    require(gear::kind(entity_kind_name(e.kind)) == e.kind &&
            gear::write(root, e, version, dim, stacks), "write complete actor");
    std::string_view reason;
    const auto load = [&] {
        return gear::read(root, e.kind, e.uuid, e.id, chunk_of(block_of(e.position)), version, dim, stacks, reason);
    };
    const auto restored = load();
    // An uninitialized camel exports its effective tame state. Loading
    // that record initializes the corresponding client bit.
    if (e.kind == EntityKind::camel) std::get<MountData>(e.mob().edit_equipped().profile.data).tame = true;
    require(restored && restored->mob() == e.mob() && restored->velocity == e.velocity &&
            restored->position == e.position && restored->on_ground == e.on_ground, "restore role, memory and gear");
    root.set("UnknownGearField", Tag::int_(1));
    require(!load(), "external fields cannot vanish silently");
}

CIRCUIT_TEST("both releases retain each undead family's clocks and materialized attributes") {
    namespace undead = server::anvil::undead;
    for (const auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& version = **BundleRegistry::select_for_replay(release, portal_rules);
        for (auto kind : {EntityKind::skeleton, EntityKind::wither_skeleton, EntityKind::stray, EntityKind::bogged,
                          EntityKind::zombie, EntityKind::drowned, EntityKind::husk, EntityKind::zombified_piglin}) {
            Entity e{kind};
            e.assign_spawn_id({11});
            e.uuid = {44, 77};
            e.position = {1., 64., 1.};
            auto& m = e.undead();
            m.no_ai = m.persistent = m.can_pick_up_loot = true;
            m.restored_hurt = 8;
            m.cooled = version.protocol == 769;
            m.yaw = m.head_yaw = 45.f;
            m.pitch = -13.f;
            m.attributes = {7, 2, 6, 1, 5};
            UndeadProfile profile;
            profile.follow_bonus = .021;
            profile.equipment[0] = {items::iron_sword, 1};
            profile.equipment[5] = {items::iron_helmet, 1};
            profile.drop_chances[0] = 2.f;
            if (e.zombie_family()) {
                e.zombie().baby = true;
                m.attributes[5] = 4;
                m.attributes[6] = 3;
                profile.knockback_bonus = .05;
                profile.reinforcements = .0625;
                if (kind == EntityKind::zombie || kind == EntityKind::husk) e.zombie().in_water_time = 81;
                if (kind == EntityKind::zombified_piglin) {
                    e.piglin().anger_time = 211;
                    e.piglin().angry_at = {3, 6};
                }
            } else if (kind == EntityKind::bogged) e.skeleton().sheared = true;
            else if (kind == EntityKind::skeleton) {
                e.skeleton().in_snow_time = 140;
                e.skeleton().conversion_time = 27;
            }
            require(m.loadout.set(profile) && e.set_projectile_tags(*EntityTags::make({"awake"})), "undead profile");
            const auto stacks = simple_gear();
            constexpr auto dim = DimensionId::overworld;
            auto root = Tag::compound();
            root.set("id", Tag::string(std::string(entity_kind_name(kind))));
            root.set("UUID", Tag::int_array({0, 44, 0, 77}));
            root.set("OnGround", Tag::boolean(false));
            if (version.protocol == 769) root.set("FallDistance", Tag::float_(0));
            else root.set("fall_distance", Tag::double_(0));
            for (const auto& [key, point] : {std::pair{"Pos", e.position}, std::pair{"Motion", e.velocity}}) {
                auto& coords = root.set(key, Tag::list(TagType::double_));
                for (double x : {point.x, point.y, point.z}) coords.push(Tag::double_(x));
            }
            require(undead::kind(entity_kind_name(kind)) == kind && undead::write(root, e, version, dim, stacks),
                    "export all materialized fields");
            std::string_view reason;
            const auto load = [&] { return undead::read(root, kind, e.uuid, e.id, {0, 0}, version, dim, stacks, reason); };
            const auto restored = load();
            require(restored && *restored == e, reason);
            root.set("CanPickUpLoot", Tag::int_(1));
            require(!load(), "a boolean in the wrong NBT type is refused");
        }
    }
}

CIRCUIT_TEST("constructed, ocean and aerial species preserve the release-specific actor fields") {
    for (const auto* release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& version = **BundleRegistry::select_for_replay(release, portal_rules);
        for (auto kind : {EntityKind::wither, EntityKind::snow_golem, EntityKind::shulker,
                          EntityKind::guardian, EntityKind::elder_guardian, EntityKind::phantom}) {
            Entity e{kind};
            e.position = {-8.5, 40., -20.5};
            auto& a = e.mob().edit_equipped();
            a.cooled = version.protocol == 769;
            auto& p = a.profile;
            if (kind == EntityKind::wither) {
                std::get<WitherData>(p.data).invulnerable = 133;
                e.mob().health = 180;
            }
            if (kind == EntityKind::snow_golem) std::get<SnowGolemData>(p.data).pumpkin = false;
            if (kind == EntityKind::shulker) {
                auto& shell = std::get<ShulkerData>(p.data);
                shell.face = 4;
                shell.peek = 61;
                shell.color = 2;
            }
            if (kind == EntityKind::phantom) {
                auto& ghost = std::get<PhantomData>(p.data);
                ghost.size = 7;
                ghost.anchor = {1, 44, -19};
            }
            round_trip_equipment(version, e);
        }
    }
}

CIRCUIT_TEST("raider role fields and both vex storage layouts round trip independently") {
    for (const auto* release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& version = **BundleRegistry::select_for_replay(release, portal_rules);
        for (auto kind : {EntityKind::pillager, EntityKind::vindicator, EntityKind::evoker,
                          EntityKind::ravager, EntityKind::vex, EntityKind::illusioner}) {
            Entity e{kind};
            e.position = {-8.5, 40., -20.25};
            auto& a = e.mob().edit_equipped();
            a.cooled = version.protocol == 769;
            auto& p = a.profile;
            p.attributes = {GearAttribute::speed, GearAttribute::follow, GearAttribute::damage};
            if (kind == EntityKind::vex) {
                auto& v = std::get<VexData>(p.data);
                v.life = 721;
                v.bound = {22, 64, -3};
                if (version.protocol == 772) v.owner = {11, 17};
                p.gear[0] = {items::iron_sword, 1};
            } else {
                auto& r = std::get<RaiderData>(p.data);
                r.patrol = {13, 54, -11};
                r.can_join = r.patrolling = true;
                r.wave = 3;
                r.raid = 7;
                if (kind == EntityKind::pillager) {
                    p.inventory.push_back({items::arrow, 5});
                    p.gear[0] = {items::crossbow, 1};
                    r.leader = true;
                }
                if (kind == EntityKind::vindicator) r.johnny = true;
                if (kind == EntityKind::evoker || kind == EntityKind::illusioner) r.spell = 13;
                if (kind == EntityKind::ravager) r.roar = 9;
            }
            round_trip_equipment(version, e);
        }
    }
}

CIRCUIT_TEST("happy ghast home and harness survive a 1.21.8 Anvil entity round trip") {
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.8", portal_rules);
    Entity e{EntityKind::happy_ghast};
    e.position = {1.5, 89., -20.25};
    auto& state = e.mob().edit_equipped();
    state.profile.data = HappyGhastData{{-2, 90, -21}, 32, 10};
    state.standing_player = true;
    state.profile.attributes = {GearAttribute::speed, GearAttribute::flight};
    state.profile.at(GearSlot::body) = {items::yellow_harness, 1};
    state.profile.drop[6] = 2.f;
    round_trip_equipment(bundle, e);
}

CIRCUIT_TEST("a horse whose armor was cleared by command can still be saved in 1.21.4") {
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.4", portal_rules);
    Entity horse{EntityKind::horse};
    horse.position = {8.5, 64., 8.5};
    auto& p = horse.mob().edit_equipped().profile;
    p.at(GearSlot::body) = {items::iron_horse_armor, 1};
    p.drop[6] = 2.f;
    require(set_actor_item(horse, 105, {}, bundle.protocol) == SlotChange::done && p.at(GearSlot::body).empty(),
            "clear the body slot");
    round_trip_equipment(bundle, horse);
}

CIRCUIT_TEST("Anvil preserves mount owners, poses, helper memories and nether equipment") {
    for (const auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(release, portal_rules);
        for (const auto kind : {EntityKind::horse, EntityKind::armor_stand, EntityKind::camel, EntityKind::allay,
                               EntityKind::hoglin, EntityKind::piglin, EntityKind::piglin_brute, EntityKind::zoglin,
                               EntityKind::strider,
                               EntityKind::donkey, EntityKind::mule, EntityKind::skeleton_horse,
                               EntityKind::zombie_horse, EntityKind::llama, EntityKind::trader_llama}) {
            Entity e{kind};
            e.position = {-8.5, 40., -20.25};
            auto& state = e.mob().edit_equipped();
            state.restored_hurt = 7;
            auto& p = state.profile;
            if (auto* m = std::get_if<MountData>(&p.data)) {
                m->owner = {810, 260};
                m->tame = true;
                if (!llama_kind(kind)) p.at(GearSlot::saddle) = {items::saddle, 1};
                if (pack_kind(kind)) {
                    if (llama_kind(kind)) {
                        m->strength = 4;
                        m->variant = 2;
                        p.at(GearSlot::body) = {items::orange_carpet, 1};
                        p.drop[6] = 2.f;
                    }
                    if (kind == EntityKind::trader_llama) m->despawn = 500;
                    p.inventory.resize(3 * m->columns());
                    p.inventory.front() = {items::stone, 17};
                    p.inventory.back() = {items::hay_block, 12};
                } else if (undead_horse(kind)) {
                    m->jump = .675;
                    p.attributes = {GearAttribute::jump};
                    if (kind == EntityKind::skeleton_horse) m->trap_age = 250;
                } else if (kind == EntityKind::camel) {
                    m->last_pose = -570;
                    require(std::abs(ground_body(e).eyes - .845f) < .00001f, "seated camel view");
                } else {
                    p.at(GearSlot::body) = {items::iron_horse_armor, 1};
                    m->maximum = 25.75;
                    m->jump = .675;
                    e.mob().health = 18.f;
                    p.attributes = {GearAttribute::jump, GearAttribute::health};
                }
            } else if (auto* s = std::get_if<StandData>(&p.data)) {
                s->small = s->arms = true;
                s->pose[0] = {3.f, 5.f, 8.f};
                s->disabled = 0x80402001U;
                p.at(GearSlot::head) = {items::iron_helmet, 1};
            } else if (auto* y = std::get_if<AllayData>(&p.data)) {
                y->liked_player = {20, 8};
                y->note_block = VillageSite{DimensionId::overworld, {1, 60, 3}};
                y->note_ticks = 564;
                y->pickup_delay = 38;
                y->duplication = 700;
                state.note = vibration::Pending{{vibration::Event::note_block_play, {1.5, 60.5, 3.5}, {2, 9}}, 3.25f, 0, 2};
                p.inventory = {{items::stone, 16}};
                p.at(GearSlot::mainhand) = {items::stone, 1};
            } else if (kind == EntityKind::strider) {
                p.at(GearSlot::saddle) = {items::saddle, 1};
                p.drop[7] = bundle.protocol == 769 ? 0.f : 2.f;
                p.forced_age = 300;
                p.love = 480;
                p.love_cause = {55, 19};
                p.attributes.push_back(GearAttribute::speed);
            } else {
                auto& n = std::get<NetherData>(p.data);
                if (kind != EntityKind::zoglin) n.overworld = 74;
                if (kind == EntityKind::piglin_brute) n.home = VillageSite{DimensionId::the_nether, {3, 64, 5}};
                if (kind == EntityKind::hoglin) n.cannot_hunt = true;
                if (kind == EntityKind::zoglin) n.baby = true;
                if (kind == EntityKind::piglin) {
                    state.admire = 1;
                    state.hunting_delay = 1277;
                    e.mob().angry_at = {88, 12};
                    e.mob().anger_time = 601;
                    p.at(GearSlot::mainhand) = {items::crossbow, 1};
                    p.drop[0] = .085f;
                    p.inventory = {{items::gold_ingot, 23}};
                }
            }
            round_trip_equipment(bundle, e);
        }
    }
}

CIRCUIT_TEST("each outpost uses local banners, a full monster pool and three cage residents") {
    namespace pieces = server::jigsaw;
    namespace rules = gameplay::detail;
    for (const auto* release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(release, portal_rules);
        const auto* jar = official_jar(b.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = server::load_server_data(b, {jar, {}}).value();
        const auto& game = *data.game;
        const auto& packs = *data.packs;
        pieces::Catalog catalog;
        catalog.level = DimensionId::overworld;
        pieces::SettlementLibrary library;
        std::size_t bytes = 16u << 20, slots = 4096, cells = 1u << 20, links = 65536;
        int radius{};
        const auto spec = server::structure_json::load(packs.resources("worldgen/structure"),
            "minecraft:pillager_outpost", bytes);
        const server::StructureRegistry::Definition def{
            "minecraft:jigsaw", "surface_structures", "beard_thin", {}, spec};
        const auto root = pieces::settlement_root(b, packs, library, def, catalog,
                                                 0, radius, bytes, slots, cells, links);
        const auto& pool = root.settlement->full_pools.at(BiomePopulation::Category::monster);
        require(root.step() == 4 && root.settlement->expansion && pool.total == 1 &&
                pool.permits(EntityKind::pillager) && !pool.permits(EntityKind::witch), "outpost only");
        unsigned residents{}, flags{};
        for (const auto& [name, source] : library.sources) {
            residents += static_cast<unsigned>(source->residents.size());
            for (const auto& cell : source->cells) {
                if (!cell.object || cell.object->saved.empty()) continue;
                protocol::Reader reader(cell.object->saved.bytes());
                const auto fields = protocol::nbt::read_network(reader).value();
                if (const auto* patterns = fields.find("patterns")) {
                    require(!reader.remaining() && patterns->items().size() == 8, "all patterns preserved");
                    ++flags;
                }
            }
        }
        require(flags == 16 && residents == 3, "two template layers and three occupants");

        Entity leader{EntityKind::pillager};
        leader.assign_spawn_id({95});
        auto& p = leader.mob().edit_equipped().profile;
        require(rules::lead_patrol(leader, &game) && rules::drops_omen(leader, &game), "complete banner");
        const auto& banner = p.at(GearSlot::head);
        require(banner.item == items::white_banner && banner.components.added().size() == 4 &&
                game.banner_layers(banner.components) == 8, "registered emblem and release-specific tooltip");
        const auto& codec = *protocol::ComponentCodec::for_protocol(b.protocol);
        for (const auto& field : banner.components.added()) {
            const auto saved = codec.to_save(field.type, field.value, data.components).value();
            require(codec.from_save(field.type, saved, data.components).value() == field.value, "canonical component");
        }
        auto seq = gameplay::RandomSequence::create(99129, rules::equipment_hashes[16], {});
        const auto bottle = rules::equipment_drops(leader, seq, false, true, b.protocol == 769, &game);
        require(bottle.count == 2 && bottle.stacks[0].item == items::ominous_bottle &&
                bottle.stacks[1] == banner && bottle.experience == 0, "captain drop without a player");
        std::get<RaiderData>(p.data).raid = 1;
        require(!rules::drops_omen(leader, &game), "wave member");
        std::get<RaiderData>(p.data).raid = 0;
        p.at(GearSlot::head) = {items::white_banner, 1};
        require(!rules::drops_omen(leader, &game), "plain cloth");
    }
}

CIRCUIT_TEST("both archives assemble the complete bastion and ancient city pool graphs") {
    namespace pieces = server::jigsaw;
    for (const auto release : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(release,portal_rules);
        const auto* jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto lookup = [](std::string_view,std::string_view) -> std::optional<bool> { return true; };
        const auto packs = data::DataPacks::load(bundle,{jar,{}},lookup).value();
        for (bool nether : {false,true}) {
            const std::string key = nether ? "minecraft:bastion_remnant" : "minecraft:ancient_city";
            const auto stage = nether ? "surface_structures" : "underground_decoration";
            pieces::Catalog catalog;
            catalog.level = nether ? DimensionId::the_nether : DimensionId::overworld;
            pieces::SettlementLibrary library;
            std::size_t bytes = 16u<<20, slots = 4096, cells = 1u<<20, links = 65536;
            int radius{};
            const auto spec = server::structure_json::load(packs.resources("worldgen/structure"),key,bytes);
            const server::StructureRegistry::Definition definition{
                "minecraft:jigsaw",stage,nether ? "none" : "beard_box",{},spec};
            const auto root = pieces::settlement_root(bundle,packs,library,definition,catalog,
                                                      0,radius,bytes,slots,cells,links);
            require(root.step() == (nether ? 4u : 7u) && !root.pool->entries.empty(),"correct source stage");
            unsigned cages{}, residents{}, sensors{};
            for (const auto& [name,source] : library.sources) {
                residents += static_cast<unsigned>(source->residents.size());
                for (const auto& cell : source->cells) {
                    if (!cell.object) continue;
                    const auto& box = *cell.object;
                    if (box.sensor) ++sensors;
                    if (!box.spawner) continue;
                    ++cages;
                    require(box.valid_spawner() && box.spawner->mob==SpawnerMob::magma_cube &&
                            box.spawner->delay==0 && box.spawner->spawn_range==4, "active magma cube cage");
                }
            }
            require(nether ? (cages==1 && residents==5) : (sensors==10 && !library.features.empty()),
                    "devices and residents retained through the connector graph");
        }
    }
}

CIRCUIT_TEST("ancient cities have the pieces of recorded official cities and pass over an absent template") {
    // Recorded with black-box servers of both releases, seed 5, in a flat
    // world whose pack allows a city every 20 chunks. The digest covers the
    // key, rotation, origin and box of every saved piece, in saved order.
    // Both releases saved the same 2,329 pieces.
    struct City { ChunkPos start; std::size_t pieces; std::uint64_t digest; };
    constexpr std::array cities{
        City{{-40, -38}, 100, 0x0c623aa11dc9f532ULL},
        City{{-39, -11}, 91, 0xaf8d59e7f73382abULL},
        City{{-36, 6}, 82, 0x695d86f398799917ULL},
        City{{-34, 23}, 83, 0x041b6e4cf69966edULL},
        City{{-31, 48}, 88, 0x056b9cb7089cf42eULL},
        City{{-17, -31}, 80, 0x70247ae2ddd7838cULL},
        City{{-15, -14}, 101, 0xea3142689eb677f9ULL},
        City{{-15, 21}, 99, 0x8c916d9a31168dd3ULL},
        City{{-15, 51}, 97, 0x601dbfc5a77f5f90ULL},
        City{{-14, 2}, 100, 0x857c08725f161f35ULL},
        City{{0, -19}, 91, 0x5bd5fd8028d665e6ULL},
        City{{5, 49}, 89, 0x6ebcd40c1ac02785ULL},
        City{{6, 9}, 95, 0xb13f886a368e49b4ULL},
        City{{10, 27}, 89, 0xee1c1a14f0698d96ULL},
        City{{11, -38}, 93, 0x9a3cd887bb48c4e9ULL},
        City{{21, 20}, 103, 0x1b3fd6b9bab250bdULL},
        City{{25, -39}, 96, 0x35be130fde3db3f1ULL},
        City{{28, -18}, 96, 0x4f7310613c349c90ULL},
        City{{29, 48}, 89, 0xd7c072b9df4cf88dULL},
        City{{31, 7}, 103, 0x09d47cf4f1edc4ebULL},
        City{{40, 41}, 86, 0x26402732a830bf5bULL},
        City{{42, 1}, 88, 0x9d54f7671b290b50ULL},
        City{{42, 30}, 97, 0xef41f1f01ae67a84ULL},
        City{{48, -39}, 88, 0xf24d05491d8c3d29ULL},
        City{{48, -14}, 105, 0x9051401e71565771ULL},
    };
    namespace pieces = server::jigsaw;
    for (const auto release : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(release,portal_rules);
        const auto* jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto lookup = [](std::string_view,std::string_view) -> std::optional<bool> { return true; };
        const auto packs = data::DataPacks::load(bundle,{jar,{}},lookup).value();
        const std::string walls = "minecraft:ancient_city/walls/intact_horizontal_wall_stairs_";
        require(data::StructureArchive::lacks(packs,bundle,walls + "5") &&
                !data::StructureArchive::lacks(packs,bundle,walls + "4") &&
                !data::StructureArchive::lacks(packs,bundle,"lab:missing"), "only the archive can declare an absence");
        pieces::Catalog catalog;
        catalog.level = DimensionId::overworld;
        pieces::SettlementLibrary library;
        std::size_t bytes = 16u<<20, slots = 4096, cells = 1u<<20, links = 65536;
        int radius{};
        const auto spec = server::structure_json::load(packs.resources("worldgen/structure"),"minecraft:ancient_city",bytes);
        const server::StructureRegistry::Definition definition{
            "minecraft:jigsaw","underground_decoration","beard_box",{},spec};
        const auto root = pieces::settlement_root(bundle,packs,library,definition,catalog,0,radius,bytes,slots,cells,links);
        for (const auto& city : cities) {
            auto random = StructureLayout::start_random(5,city.start);
            std::size_t budget = 1u<<20;
            const auto built = pieces::assemble(bundle,catalog,root,city.start,random,budget,{},5,
                                                [](int,int) { return 36; });
            require(built && built->pieces.size() == city.pieces, "piece count of a recorded city");
            std::uint64_t digest = 14695981039346656037ULL;
            for (const auto& piece : built->pieces) {
                const auto& [low,high] = piece.box;
                const auto& settled = *piece.element->settlement;
                const auto line = std::format("{} {} {} {} {} {} {} {} {} {} {}\n",
                    settled.feature.empty() ? piece.element->location : settled.feature,
                    std::to_underlying(piece.rotation), piece.origin.x, piece.origin.y, piece.origin.z,
                    low.x, low.y, low.z, high.x, high.y, high.z);
                for (const unsigned char c : line) digest = (digest ^ c) * 1099511628211ULL;
            }
            require(digest == city.digest, "pieces of a recorded city");
        }
    }
}

CIRCUIT_TEST("a deep dark world loads the built-in ores and structures") {
    // Built-in diamond and redstone ores start 80 and 32 blocks below the world.
    for (const auto release : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(release,portal_rules);
        const auto* jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        DensityPack pack;
        pack.files.erase(pack.plains);
        pack.replace(pack.preset,"minecraft:plains","minecraft:deep_dark");
        pack.replace(pack.settings,R"("size_vertical":2)",R"("size_vertical":1)");
        pack.files[pack.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":-64,"to_y":160,"from_value":1,"to_value":-1})";
        pack.save();
        const auto data = server::load_server_data(bundle,{jar,{pack.root.string()}}).value();
        const auto world = server::read_spatial_preset(bundle,*data.packs,"lab:hollow",5,true,ClimateTies::column,true);
        require(world && (*world)->structures(), world ? "structures" : world.error());
    }
}

CIRCUIT_TEST("every equipped structure resident is deterministic at transformed targets in both archives") {
    constexpr std::array templates{
        "village/common/animals/horses_1", "village/common/animals/horses_2", "village/common/animals/horses_3",
        "village/common/animals/horses_4", "village/common/animals/horses_5", "village/taiga/houses/taiga_armorer_2",
        "village/desert/camel_spawn", "pillager_outpost/feature_cage_with_allays", "bastion/mobs/hoglin",
        "bastion/mobs/crossbow_piglin", "bastion/mobs/sword_piglin", "bastion/mobs/melee_piglin",
        "bastion/mobs/melee_piglin_always"
    };
    for (const auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(release, portal_rules);
        const auto* jar = official_jar(b.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto packs = data::DataPacks::load(b, {jar, {}}, {}).value();
        std::array<unsigned, 7> counts{};
        for (auto key : templates) {
            const auto root = server::template_nbt::load(b, packs, "minecraft:" + std::string(key),
                                                         server::template_nbt::read_root).value();
            const auto* entities = root.find("entities");
            require(entities && !entities->items().empty(), "expected a populated template");
            for (const auto& record : entities->items()) {
                auto body = *record.find("nbt");
                const auto kind = gear::kind(body.find("id")->text());
                if (!kind) continue;
                ++counts.at(std::to_underlying(*kind) - 59);
                for (float yaw : {-90.f, 0.f, 90.f, 180.f}) {
                    const Vec3 target{-16.5, 65., 16.75};
                    LevelRandom first(543212), again(543212);
                    const auto actor = server::settlement_resident(body, target, yaw, first, b);
                    require(actor && actor->kind == kind && !actor->id.value && actor->uuid == entity::Uuid{} &&
                            actor->position == target && actor->mob().yaw == yaw &&
                            actor == server::settlement_resident(body, target, yaw, again, b) && first.state() == again.state(),
                            "authoring world identifiers do not own the placed actor");
                    if (yaw == 0.f) round_trip_equipment(b, *actor);
                }
                LevelRandom trial(12);
                const auto before = trial.state();
                body.set("UnsupportedProperty", Tag::int_(3));
                require(!server::settlement_resident(body, {}, 0.f, trial, b) && trial.state() == before,
                        "failed template projection preserves the placement stream");
            }
        }
        require(counts == std::array<unsigned, 7>{7, 2, 1, 2, 1, 2, 2}, "all seventeen template actors");
    }
}
} // namespace
} // namespace circuit::test
