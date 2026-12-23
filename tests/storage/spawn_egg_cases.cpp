// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/protocol/components.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/world_directory.hpp>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
namespace storage = circuit::storage;
constexpr circuit::entity::Uuid ns{53, 71};
constexpr PlayerKey player{25, 59};
constexpr Vec3 feet{8.5, 64, 2.5};
constexpr auto ow = DimensionId::overworld;
static_assert(sizeof(animal::CowOrigin) == 1 && sizeof(animal::CowActivity) == 24);
static_assert(static_cast<unsigned>(animal::CowOrigin::cage_flock) == 10);
static_assert(static_cast<unsigned>(animal::CowOrigin::egg_cow) == 11);
static_assert(static_cast<unsigned>(animal::CowOrigin::egg_flock) == 12);
constexpr BlockPos cage{9, 64, 2}, pad{10, 64, 2};

PlayerUse click(BlockPos p, std::uint8_t slot, bool survival) {
    return {player, slot, p, Direction::up, Direction::east, Direction::east, false, survival, 3, 3};
}

CIRCUIT_TEST("spawn egg hand, child, mite and configured cage survive a durable log and a fresh column checkpoint") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        storage::Checkpoint base{game, std::string(portal_rules), 91, {}, {}};
        base.state.entity_namespace = ns;
        base.state.next_entity_id = 1;
        base.state.difficulty = 2;
        auto live = rt::strict_engine_factory()(bundle, 91, {}, &base.state);
        Admissions admit;
        live->advance(admit({ticket(1, {}, 0), SetGameRule{"doMobSpawning", 0}}));
        const PassiveSpawner before{AnimalSpecies::pig, 1273, 256, 720, 5, 7, 12, 3};
        SpawnAnimal parent{AnimalSpecies::sheep, {8.5, 64, 4.5}};
        parent.wool_color = 14;
        live->advance(admit({place({8, 63, 2}, blocks::stone()), place({8, 63, 4}, blocks::stone()), place(pad, blocks::stone()),
                             PlayerPresence{player, feet}, PlayerMode{player, 0}, parent,
                             SetBlock{cage, registry_block("spawner").raw(), {}, true, before},
                             SetPlayerSlot{player, 45, {items::chicken_spawn_egg, 3}},
                             SetPlayerSlot{player, 36, {items::sheep_spawn_egg, 2}}}));
        base.state = live->dump();
        require(base.state.next_entity_id == 2 && block_entity_at(base.state, cage) &&
                block_entity_at(base.state, cage)->spawner->delay == 1272, "saved parent and active cage");
        const TickInput actions{base.state.time + 1,
            admit({click(cage, 45, false), click(cage, 45, true), PlayerUseAnimal{player, {1}, 0, true},
                   PlayerMode{player, 1}, SetPlayerSlot{player, 36, {items::endermite_spawn_egg, 1}}, click(pad, 36, false)})};
        live->advance(actions.commands);
        auto after = base;
        after.state = live->dump();
        const auto& inventory = after.state.players.at(0);
        auto changed = before;
        changed.species = AnimalSpecies::chicken;
        changed.delay -= 2;
        require(of_kind(live->events(), TraceKind::command_rejected).size() == 1 &&
                of_kind(live->events(), TraceKind::spawn_egg_sound).size() == 1 &&
                of_kind(live->events(), TraceKind::spawn_egg_child).size() == 1 &&
                block_entity_at(after.state, cage)->spawner == changed &&
                inventory.slots[45] == ItemStack{items::chicken_spawn_egg, 2} &&
                inventory.slots[36] == ItemStack{items::endermite_spawn_egg, 1} &&
                live->entity(ow, {2}).value().animal().wool_color == 14 &&
                live->entity(ow, {3}).value().kind == EntityKind::endermite, "one refused stale click, two births and one cage");

        MemoryFilesystem fs;
        const storage::Path root{"/spawn-egg"};
        {
            storage::WorldDirectory writer(fs, root, game, base.rules_id, ns);
            writer.checkpoint_columns(base).value();
            writer.append(actions, true).value();
        }
        auto first = fs.crashed();
        {
            storage::WorldDirectory journal(first, root, game, base.rules_id, ns);
            const auto recovered = journal.recover().value().value();
            require(recovered.checkpoint == base && recovered.inputs == std::vector{actions},
                    "durable log carries the original commands");
            auto replay = circuit::oracle::oracle_engine_factory()(bundle, 91, {}, &recovered.checkpoint.state);
            replay->advance(recovered.inputs.at(0).commands);
            require(replay->trace() == live->trace() && replay->events() == live->events() &&
                    replay->dump() == after.state && digest(replay->dump()) == digest(after.state),
                    "cold replay preserves every random draw and ordered receipt");
            journal.checkpoint_columns(after).value();
        }
        auto second = first.crashed();
        const auto settled = storage::WorldDirectory(second, root, game, base.rules_id, ns).recover().value().value();
        require(settled.inputs.empty() && settled.checkpoint == after &&
                storage::decode_checkpoint(storage::encode_checkpoint(after), {.expected_entity_namespace = ns}) == after,
                "the column and whole checkpoint agree with the replayed state");
        auto restored = rt::strict_engine_factory()(bundle, 91, {}, &settled.checkpoint.state);
        const auto next = admit({PlayerPresence{player, feet}});
        restored->advance(next);
        live->advance(next);
        require(restored->dump() == live->dump() && restored->trace() == live->trace() &&
                restored->persistence() == live->persistence(), "same next turn after reopening the saved world");
    }
}

CIRCUIT_TEST("spawn egg families in the Nether and the End survive log replay and a cold column checkpoint") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto level : {DimensionId::the_nether, DimensionId::the_end}) {
            const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
            storage::Checkpoint base{game, std::string(portal_rules), 91, {}, {}};
            base.state.entity_namespace = ns;
            base.state.next_entity_id = 1;
            base.state.difficulty = 2;
            auto live = rt::strict_engine_factory()(bundle, 91, {}, &base.state);
            Admissions admit;
            const auto here = [level](std::size_t) { return level; };
            live->advance(admit({ticket(1, {}, 0)}, here));
            live->advance(admit({place({8, 63, 2}, blocks::stone()), place(cage, blocks::stone()),
                                 PlayerPresence{player, feet}, PlayerMode{player, 0}}, here));
            base.state = live->dump();
            std::vector<CommandBody> adults{PlayerPresence{player, feet}}, young{PlayerPresence{player, feet}};
            std::uint64_t id{};
            for (const auto item : {items::cow_spawn_egg, items::sheep_spawn_egg,
                                    items::chicken_spawn_egg, items::pig_spawn_egg}) {
                adults.emplace_back(SetPlayerSlot{player, 36, {item, 1}});
                adults.emplace_back(click(cage, 36, true));
                young.emplace_back(SetPlayerSlot{player, 45, {item, 1}});
                young.emplace_back(PlayerUseAnimal{player, {++id}, 1, true});
            }
            std::vector<TickInput> log;
            log.push_back({base.state.time + 1, admit(std::move(adults), here)});
            log.push_back({base.state.time + 2, admit(std::move(young), here)});
            live->advance(log[0].commands);
            require(of_kind(live->events(), TraceKind::spawn_egg_sound).size() == 4, "four local adult profiles");
            live->advance(log[1].commands);
            auto after = base;
            after.state = live->dump();
            const auto& stock = after.state.level(level).entities;
            require(of_kind(live->events(), TraceKind::spawn_egg_child).size() == 4 && stock.size() == 8 &&
                    after.state.overworld().entities.empty() && after.state.players.at(0).slots[45].empty(),
                    "each off-hand action adds a child to the right dimension");
            require(storage::detail::saving_format(after).value().animal_levels &&
                    storage::decode_checkpoint(storage::encode_checkpoint(after)) == after, "whole world recovery");
            MemoryFilesystem fs;
            const storage::Path root{"/egg-family"};
            {
                storage::WorldDirectory writer(fs, root, game, base.rules_id, ns);
                writer.checkpoint_columns(base).value();
                for (const auto& input : log) writer.append(input, true).value();
            }
            auto cold = fs.crashed();
            {
                storage::WorldDirectory journal(cold, root, game, base.rules_id, ns);
                const auto recovered = journal.recover().value().value();
                require(recovered.checkpoint == base && recovered.inputs == log, "level and both hands survive the log");
                auto replay = circuit::oracle::oracle_engine_factory()(bundle, 91, {}, &recovered.checkpoint.state);
                for (const auto& input : recovered.inputs) replay->advance(input.commands);
                require(replay->dump() == after.state && replay->trace() == live->trace() &&
                        replay->events() == live->events() && replay->changes() == live->changes(),
                        "identical family records and receipts after replay");
                journal.checkpoint_columns(after).value();
            }
            auto disk = cold.crashed();
            const auto settled = storage::WorldDirectory(disk, root, game, base.rules_id, ns).recover().value().value();
            require(settled.inputs.empty() && settled.notes.empty() && settled.checkpoint == after, "latest generation");
            auto restored = rt::strict_engine_factory()(bundle, 91, {}, &settled.checkpoint.state);
            const auto next = admit({PlayerPresence{player, feet}}, here);
            restored->advance(next);
            live->advance(next);
            require(restored->dump() == live->dump() && restored->trace() == live->trace() &&
                    restored->persistence() == live->persistence(), "same adult and baby turns after a cold restart");
        }
    }
}

CIRCUIT_TEST("spawn egg marker 103 keeps the species, dimension and admission origin distinct") {
    using enum animal::CowOrigin;
    using namespace storage::detail;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto level : {DimensionId::the_nether, DimensionId::the_end}) {
            for (auto kind : {EntityKind::cow, EntityKind::pig, EntityKind::sheep, EntityKind::chicken}) {
                storage::Checkpoint c{game, std::string(portal_rules), 91, {}, {}};
                c.state.entity_namespace = ns;
                c.state.time = 39;
                c.state.next_entity_id = 2;
                const ChunkKey key{level, {-1, 0}};
                auto& layer = c.state.level(level);
                layer.chunks.push_back({key.pos, 1, ChunkLevel::unloaded, 34, 34});
                auto& actor = layer.entities.emplace_back(kind);
                actor.assign_spawn_id({1});
                actor.uuid = {8, 1};
                actor.position = {-.25, 64, .5};
                actor.last_tick = 34;
                auto& a = actor.animal();
                if (kind == EntityKind::chicken) a.timers.egg_lay_time = 6173;
                const bool cow = kind == EntityKind::cow;
                a.activity.origin = cow ? egg_cow : egg_flock;
                a.activity.yaw = 180.5f;
                const auto full = storage::encode_checkpoint(c);
                const auto part = encode_column(layer, 55);
                require(full.at(11) == std::byte{103} && part.at(11) == std::byte{103} &&
                        storage::decode_checkpoint(full) == c && decode_column(part, key, 55) == layer,
                        "dimension marker and existing activity bytes cover an unloaded adult");
                auto wrong = layer;
                wrong.dimension = ow;
                bool refused = false;
                try { (void)encode_column(wrong, 55); }
                catch (const std::invalid_argument&) { refused = true; }
                require(refused, "reject an off-world adult in an Overworld column");
                for (auto bad : {cow ? egg_flock : egg_cow, cow ? mobile : walking_flock,
                                 cow ? cage_cow : cage_flock, cow ? wild_cow : wild_flock,
                                 static_cast<animal::CowOrigin>(13)}) {
                    a.activity.origin = bad;
                    require(!saving_format(c), "refuse swapped species, summons, cages, habitat or unknown origin");
                }
            }
        }
    }
}

CIRCUIT_TEST("spawn egg entity data keeps movement, visibility and persistence through journal and cold columns") {
    namespace wire = circuit::protocol;
    using wire::nbt::Tag;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto& codec = *wire::ComponentCodec::for_protocol(bundle.protocol);
        const auto type = EggData::component(bundle.protocol).value();
        for (bool fixed : {false, true}) for (bool floating : {false, true}) {
            EggData profile;
            profile.kind = EntityKind::pig;
            profile.age = floating ? -100 : 17;
            profile.visible = true;
            profile.no_ai = fixed;
            profile.no_gravity = floating;
            profile.persistent = fixed != floating;
            auto source = Tag::compound();
            source.set("id", Tag::string("pig"));
            source.set("Age", Tag::int_(profile.age));
            source.set("CustomNameVisible", Tag::boolean(true));
            source.set("NoAI", Tag::boolean(profile.no_ai));
            source.set("NoGravity", Tag::boolean(profile.no_gravity));
            source.set("PersistenceRequired", Tag::boolean(profile.persistent));
            auto item = named(items::cow_spawn_egg, 2, "After restart", 0, bundle.protocol);
            const auto name = item.components;
            item.components = ComponentPatch::make(bundle.protocol,
                {name.added().front(), {type, codec.from_save(type, source, {}).value()}}, {}, {});
            auto data = std::make_shared<GameData>();
            data->egg_data_of = [profile, item](const ComponentPatch& patch) -> std::optional<EggData> {
                if (patch == item.components) return profile;
                return {};
            };
            rt::EngineOptions options;
            options.data = data;
            storage::Checkpoint base{game, std::string(portal_rules), 91, {}, {}};
            base.state.entity_namespace = ns;
            base.state.next_entity_id = 1;
            auto live = rt::strict_engine_factory()(bundle, 91, options, &base.state);
            Admissions admit;
            live->advance(admit({ticket(1, {}, 0), SetGameRule{"doMobSpawning", 0}}));
            live->advance(admit({place({8, 63, 2}, blocks::stone()), place(pad, blocks::stone()),
                                 PlayerPresence{player, feet}, PlayerMode{player, 0}, SetPlayerSlot{player, 36, item}}));
            base.state = live->dump();
            const TickInput tick{base.state.time + 1, admit({PlayerPresence{player, feet}, click(pad, 36, true)})};
            live->advance(tick.commands);
            const auto born = live->appearance(ow, {1}).value();
            require(born.kind == EntityKind::pig && born.animal_name() == name && born.animal_name_visible() &&
                    born.animal().timers.age == profile.age && born.animal().timers.no_ai == fixed &&
                    born.animal().no_gravity == floating && born.animal_traits().persistent == profile.persistent,
                    "the placed pig carries the complete requested profile");
            auto after = base;
            after.state = live->dump();
            require(after.state.players.at(0).slots[36].count == 1 &&
                    after.state.players.at(0).slots[36].components == item.components,
                    "the remaining egg keeps its original bytes");
            MemoryFilesystem fs;
            const storage::Path root{"/egg-profile"};
            {
                storage::WorldDirectory writer(fs, root, game, base.rules_id, ns);
                writer.checkpoint_columns(base).value();
                writer.append(tick, true).value();
            }
            auto first = fs.crashed();
            {
                storage::WorldDirectory reader(first, root, game, base.rules_id, ns);
                const auto saved = reader.recover().value().value();
                require(saved.checkpoint == base && saved.inputs == std::vector{tick},
                        "the journal recovers the original configured stack and hand");
                auto replay = circuit::oracle::oracle_engine_factory()(bundle, 91, options, &saved.checkpoint.state);
                replay->advance(saved.inputs.front().commands);
                require(replay->dump() == after.state && replay->trace() == live->trace() &&
                        replay->events() == live->events(), "the oracle reconstructs the same spawn and debit");
                reader.checkpoint_columns(after).value();
            }
            auto second = first.crashed();
            const auto saved = storage::WorldDirectory(second, root, game, base.rules_id, ns).recover().value().value();
            require(saved.checkpoint == after && saved.inputs.empty() &&
                    storage::decode_checkpoint(storage::encode_checkpoint(after), {.expected_entity_namespace = ns}) == after,
                    "both native readers preserve the entire pig and hand");
            auto restored = rt::strict_engine_factory()(bundle, 91, options, &saved.checkpoint.state);
            for (int i = 0; i < 3; ++i) {
                const auto next = admit({PlayerPresence{player, feet}});
                live->advance(next);
                restored->advance(next);
                require(live->dump() == restored->dump() && live->events() == restored->events() &&
                        live->persistence() == restored->persistence(), "the next movement and age updates agree");
            }
        }
    }
}

CIRCUIT_TEST("spawn egg entity data counts ten nonpersistent cattle after a cold load at the 400 tick boundary") {
    using circuit::protocol::ComponentCodec;
    using circuit::protocol::nbt::Tag;
    constexpr Vec3 actor{.5, -63., .5};
    constexpr auto visitor = PlayerPresence{player, actor};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        for (const auto mode : {0, 1, 2, 3}) {
            const bool labelled = mode == 1;
            const bool fixed = mode >= 2;
            const bool persistent = mode == 3;
            auto eggs = labelled ? named(items::cow_spawn_egg, 10, "Herd", 0, bundle.protocol)
                                  : ItemStack{items::cow_spawn_egg, 10};
            rt::EngineOptions options;
            options.native_plains_habitat = true;
            options.flat_layers = {{"minecraft:grass_block", 1}};
            options.overworld_spawn = {0, -64, 0};
            if (fixed) {
                auto tag = Tag::compound();
                tag.set("id", Tag::string("minecraft:cow"));
                tag.set("PersistenceRequired", Tag::boolean(persistent));
                tag.set("NoAI", Tag::boolean(true));
                tag.set("NoGravity", Tag::boolean(true));
                const auto& codec = *ComponentCodec::for_protocol(bundle.protocol);
                const auto type = EggData::component(bundle.protocol).value();
                eggs.components = ComponentPatch::make(bundle.protocol, {{type, codec.from_save(type, tag, {}).value()}}, {}, {});
                auto data = std::make_shared<GameData>();
                data->egg_data_of = [eggs, persistent](const ComponentPatch& patch) -> std::optional<EggData> {
                    if (patch != eggs.components) return {};
                    EggData selected;
                    selected.kind = EntityKind::cow;
                    selected.no_ai = selected.no_gravity = true;
                    selected.persistent = persistent;
                    return selected;
                };
                options.data = std::move(data);
            }
            storage::Checkpoint seed{game, std::string(portal_rules), 41, {}, {}};
            seed.state.entity_namespace = ns;
            seed.state.next_entity_id = 1;
            seed.state.time = 396;
            auto live = rt::strict_engine_factory()(bundle, 41, options, &seed.state);
            Admissions admit;
            live->advance(admit({ticket(2, {2, 0}, 2), SetGameRule{"randomTickSpeed", 0}, visitor, PlayerMode{player, 0}}));
            std::vector<CommandBody> clicks{visitor, SetPlayerSlot{player, 36, eggs}};
            for (int i = 0; i < 10; ++i) clicks.emplace_back(click({2, -64, 0}, 36, true));
            live->advance(admit(std::move(clicks)));
            const auto placed = live->dump();
            require(placed.next_entity_id == 11 && placed.players.at(0).slots[36].empty(),
                    "ten cattle placed by hand before the next population check");
            for (const auto& e : placed.level(ow).entities)
                require(e.animal_traits().persistent == persistent && e.animal().timers.no_ai == fixed &&
                        e.animal_display().present() == labelled, "the display is independent of persistence and AI");

            for (bool tag_one : {false, true}) {
                if (tag_one && persistent) continue;
                auto branch = rt::strict_engine_factory()(bundle, 41, options, &placed);
                std::vector<CommandBody> commands{visitor};
                if (tag_one) {
                    commands.emplace_back(SetPlayerSlot{player, 45, named(items::name_tag, 1, "Herd", 0, bundle.protocol)});
                    commands.emplace_back(PlayerUseAnimal{player, {1}, 1, true});
                }
                branch->advance(admit(std::move(commands)));
                seed.state = branch->dump();
                require(seed.state.time == 399 && branch->entity(ow, {1})->animal_display().persistent == tag_one,
                        "only a successful name tag forces persistence on the display");
                const auto reopened = storage::decode_checkpoint(storage::encode_checkpoint(seed),
                                                                  {.expected_entity_namespace = ns}).value();
                require(reopened == seed, "the full count survives a native checkpoint");
                auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, options, &reopened.state);
                const auto next = admit({visitor});
                branch->advance(next);
                oracle->advance(next);
                const auto after = branch->dump();
                require(after == oracle->dump() && branch->trace() == oracle->trace() && after.time == 400 &&
                        (persistent || tag_one ? after.next_entity_id > 11 : after.next_entity_id == 11),
                        "one free place admits a group, while ten ordinary or merely labelled cattle fill the cap");
            }
        }
    }
}
} // namespace
