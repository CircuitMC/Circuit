// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../../src/server/cart_data.hpp"
#include <circuit/gameplay/spawner.hpp>
#include <algorithm>
#include <format>
#include <span>

namespace circuit::test::avatar {
namespace {
constexpr BlockPos cage{6, 0, 6};
constexpr protocol::WirePosition at{cage.x, cage.y, cage.z};

SetBlock profile(AnimalSpecies species, std::int16_t delay) {
    return {cage, registry_block("spawner").raw(), std::nullopt, true,
            PassiveSpawner{species, delay, 17, 17, 3, 3, 15, 2}};
}

CIRCUIT_TEST("mobile and fixed spawners require a target available in the saved release") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        for (auto target : {SpawnerMob::none, SpawnerMob::zombie, SpawnerMob::happy_ghast}) {
            const bool allowed = target != SpawnerMob::happy_ghast || bundle.protocol == 772;
            const PassiveSpawner clock{target};
            auto tag = protocol::nbt::Tag::compound();
            server::cart_data::save_cage(tag, clock);
            const auto parsed = server::cart_data::cage(tag, bundle.protocol);
            require(allowed ? parsed == clock : !parsed, "cart NBT only accepts available targets");

            SummonEntity summon{"minecraft:spawner_minecart", {6.5, 0., 6.5}, {}};
            summon.cart.emplace().cage = clock;
            require(supports_extension({1, summon}, portal_rules, game) == allowed, "cart input matches its release");
            CartData data;
            data.type = CartType::spawner;
            data.cage = clock;
            Entity cart{EntityKind::minecart};
            cart.minecart().load = CartRecord(data);
            require(cart.supports_cart(bundle) == allowed, "cart restore matches its release");
            if (target == SpawnerMob::none) continue;
            BlockEntity block{};
            block.kind = BlockType::other;
            block.spawner = clock;
            require(block.valid_spawner() && block.bound_protocol(bundle.protocol) == allowed,
                    "a fixed cage without alternatives has the same release gate");
        }
    }
}

// Independent short tags and field order from the two observed protocols.
// Initial columns and incremental updates omit block identity and coordinates.
void fields(protocol::Writer& w, std::string_view animal, std::int16_t delay) {
    const auto text = [&](std::string_view s) {
        w.u16(static_cast<std::uint16_t>(s.size())).raw(std::as_bytes(std::span(s)));
    };
    const auto number = [&](std::string_view key, std::int16_t value) {
        w.u8(2);
        text(key);
        w.i16(value);
    };
    w.u8(10);
    number("MaxNearbyEntities", 3);
    number("RequiredPlayerRange", 15);
    number("SpawnCount", 3);
    w.u8(10);
    text("SpawnData");
    w.u8(10);
    text("entity");
    w.u8(8);
    text("id");
    text(animal);
    w.u8(0).u8(0);
    number("MaxSpawnDelay", 17);
    number("SpawnRange", 2);
    number("Delay", delay);
    number("MinSpawnDelay", 17);
    w.u8(0);
}

struct Cages : Host {
    net::ConnId bob{};
    std::size_t cursor{};
    const std::vector<int> changes{packet("block_update"), packet("block_entity_data"), packet("block_event"),
                                   packet("section_blocks_update"), packet("level_event")};
    const bool modern = bundle.protocol == 772;

    Cages(const char* version, runtime::EngineFactory factory,
          view::ChunkProjection camera = view::ChunkProjection::current)
        : Host(version, portal_rules, nullptr, 1, true, {}, false, 2, false, factory,
               std::numeric_limits<std::size_t>::max(), camera) {
        join();
        const auto peer = network.connect(bundle.protocol);
        bob = peer->id();
        network.admit({peer, {protocol::Uuid{2, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(bob, play("accept_teleportation").varint(1).take());
        tick({SetGameRule{"doMobSpawning", 0}, SetGameRule{"randomTickSpeed", 0}});
        tick();
        drain();
    }
    void drain() {
        selected({});
        selected(bob, cursor, {});
    }
    void both(const std::vector<Bytes>& expected) {
        require(selected(changes) == expected, "ordered cage updates for Alice");
        require(selected(bob, cursor, changes) == expected, "ordered cage updates for Bob");
    }
    std::vector<Bytes> update(std::string_view animal, std::int16_t delay) const {
        protocol::Writer data;
        data.varint(modern ? 6 : 7).position(at).varint(9);
        fields(data, animal, delay);
        return {wire.block_update(at, modern ? 2919 : 2916), data.take()};
    }
    Bytes action() const {
        return protocol::Writer{}.varint(modern ? 7 : 8).position(at).u8(1).u8(0).varint(modern ? 185 : 182).take();
    }
    void teleport(std::string_view text, int sequence) {
        command(text);
        tick();
        network.receive(bob, play("accept_teleportation").varint(sequence).take());
    }
};

CIRCUIT_TEST("a configured spawner sends one reset after a negative delay and the delivered event on the next tick") {
    for (auto version : {"java-1.21.4", "java-1.21.8"})
        for (auto factory : {runtime::strict_engine_factory(), oracle::oracle_engine_factory()}) {
            Cages h(version, factory);
            h.tick({profile(AnimalSpecies::cow, -1)});
            h.both(h.update("minecraft:cow", 16));
            h.sessions.publish(*h.engine, h.out);
            h.out.flush();
            h.both({});
            // Replacing delay 16 with 17 and counting down brings the
            // same profile back to 16. The accepted write is still visible.
            h.tick({profile(AnimalSpecies::cow, 17)});
            auto next = h.modern ? h.update("minecraft:cow", 16) : std::vector<Bytes>{};
            next.push_back(h.action());
            h.both(next);
            h.tick({profile(AnimalSpecies::pig, 6)});
            h.both(h.modern ? h.update("minecraft:pig", 5) : std::vector<Bytes>{});
            const auto current = h.engine->block_entity(level, cage).value().value().spawner.value();
            require(current.species == (h.modern ? AnimalSpecies::pig : AnimalSpecies::cow) &&
                    current.delay == (h.modern ? 5 : 14), "only 772 reconfigures a cage in place");
            h.tick();
            h.both({});
            h.tick({place(cage, blocks::air())});
            h.both({h.wire.block_update(at, 0)});
            h.tick({profile(AnimalSpecies::sheep, -1)});
            h.both(h.update("minecraft:sheep", 16));
            h.tick({place(cage, blocks::air())});
            h.both({h.wire.block_update(at, 0)});
            h.tick();
            h.both({});
        }
}

CIRCUIT_TEST("a cage action reaches a non-subscriber inside the integer radius and a new column carries its live delay") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Cages h(version, runtime::server_engine_factory());
        int seq = 1;
        for (bool inside : {false, true}) {
            h.teleport(inside ? "tp Bob 69.90 0 6.5" : "tp Bob 70.05 0 6.5", ++seq);
            require(h.sessions.find(h.bob)->position.x == (inside ? 69.90 : 70.05), "radius control");
            h.drain();
            h.tick({profile(AnimalSpecies::cow, -1)});
            require(h.selected(h.changes) == h.update("minecraft:cow", 16) &&
                    h.selected(h.bob, h.cursor, h.changes).empty(), "only the watcher gets the block and its data");
            h.tick();
            require(h.selected(h.changes) == std::vector<Bytes>{h.action()} &&
                    h.selected(h.bob, h.cursor, h.changes) == (inside ? std::vector<Bytes>{h.action()} : std::vector<Bytes>{}),
                    "the block event is independent of the subscription");
            h.tick({place(cage, blocks::air())});
            h.drain();
        }
        h.tick({profile(AnimalSpecies::chicken, 8)});
        require(h.selected(h.changes) == h.update("minecraft:chicken", 7), "initial countdown");
        h.teleport("tp Bob 9.5 0 6.5", ++seq);
        const auto packets = h.selected(h.bob, h.cursor, {h.packet("level_chunk_with_light"), h.packet("block_entity_data"),
                                                        h.packet("block_event"), h.packet("block_update")});
        protocol::Writer column;
        column.varint(1).u8(0x66).i16(0).varint(9);
        fields(column, "minecraft:chicken", 6);
        unsigned hits{};
        for (const auto& bytes : packets) {
            require(protocol::open_packet(bytes)->id == h.packet("level_chunk_with_light"), "no incremental replay on entry");
            if (!std::ranges::search(bytes, column.bytes()).empty()) ++hits;
        }
        require(hits == 1 && h.selected(h.changes).empty(), "one live cage in the new column, no countdown stream");
    }
}

CIRCUIT_TEST("a cage animal is visible before the level effect and receives status 20 before the cooldown update") {
    for (auto version : {"java-1.21.4", "java-1.21.8"})
        for (auto factory : {runtime::strict_engine_factory(), oracle::oracle_engine_factory()}) {
            Cages h(version, factory);
            const auto grass = registry::find_block(h.bundle.schema.content_release, "grass_block").value();
            const auto surface = BlockState::registered(registry::block(grass).default_state);
            const auto& tables = *protocol::ContentTables::for_protocol(h.bundle.protocol);
            const server::BlockPalette palette{tables, *evidence::ContentMapping::for_game_version(h.bundle.schema.content_release)};
            std::vector<CommandBody> pad;
            std::vector<Bytes> ground;
            for (int x = 3; x <= 9; ++x)
                for (int z = 3; z <= 9; ++z) {
                    pad.push_back(place({x, -1, z}, surface));
                    ground.push_back(h.wire.block_update({x, -1, z}, palette.wire(surface)));
                }
            h.tick(std::move(pad));
            h.both(ground);
            h.tick({profile(AnimalSpecies::cow, 1)});
            h.both(h.update("minecraft:cow", 0));
            auto channels = h.changes;
            for (auto name : {"bundle_delimiter", "add_entity", "set_entity_data", "entity_event"})
                channels.push_back(h.packet(name));
            bool seen{};
            for (int attempt = 0; attempt < 20 && !seen; ++attempt) {
                h.tick();
                const auto frames = h.selected(channels);
                require(frames == h.selected(h.bob, h.cursor, channels), "both observers see the same cage and entity IDs");
                if (frames.empty()) continue;
                seen = true;
                std::size_t i{};
                std::vector<Bytes> repeats;
                const auto delimiter = protocol::Writer{}.varint(0).take();
                while (i < frames.size() && frames[i] == delimiter) {
                    auto spawn_packet = protocol::open_packet(frames.at(++i)).value();
                    require(spawn_packet.id == h.packet("add_entity"), "spawn inside bundle");
                    const auto number = spawn_packet.fields.varint().value();
                    const auto health = protocol::Writer{}.varint(h.modern ? 92 : 93).varint(number)
                        .u8(9).varint(3).f32(10).u8(255).take();
                    require(frames.at(++i) == health && frames.at(++i) == delimiter, "initial health inside bundle");
                    require(frames.at(++i) == h.wire.level_event(2004, at, 0) &&
                            frames.at(++i) == h.wire.entity_event(number, 20), "effect targets only this animal");
                    repeats.push_back(health);
                    ++i;
                }
                require(!repeats.empty(), "at least one cage birth");
                for (const auto& packet : h.update("minecraft:cow", 17)) require(frames.at(i++) == packet, "cooldown follows births");
                for (const auto& packet : repeats) require(frames.at(i++) == packet, "deferred metadata follows cooldown");
                require(i == frames.size(), "no extra effects");
            }
            require(seen, "grass and light allow a real spawn");
            h.tick();
            h.both({h.action()});
        }
}

CIRCUIT_TEST("mob spawners announce each hostile birth before the matching cage smoke and entity event") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Cages h(version, runtime::strict_engine_factory());
        h.tick({SetDifficulty{2}, SetGameRule{"doDaylightCycle", 0}, SetDayTime{18000}});
        h.drain();
        auto write = profile(AnimalSpecies::cow, 1);
        require(gameplay::set_spawner_target(*write.spawner, EntityKind::creeper), "creeper profile");
        h.tick({write});
        h.both(h.update("minecraft:creeper", 0));
        const std::vector<int> channels{h.packet("add_entity"), h.packet("level_event"), h.packet("entity_event")};
        bool observed{};
        for (int n = 0; n < 24 && !observed; ++n) {
            h.tick();
            const auto frames = h.selected(channels);
            require(frames == h.selected(h.bob, h.cursor, channels), "both viewers track the same ids");
            if (frames.empty()) continue;
            require(frames.size() % 3 == 0 && frames.size() <= 9, "one effect pair per creature");
            for (std::size_t i = 0; i < frames.size(); i += 3) {
                auto spawn = protocol::open_packet(frames.at(i)).value();
                require(spawn.id == h.packet("add_entity"), "entity arrives first");
                const int id = spawn.fields.varint().value();
                require(frames[i + 1] == h.wire.level_event(2004, at, 0) &&
                        frames[i + 2] == h.wire.entity_event(id, 20), "correct position and runtime id");
            }
            observed = true;
        }
        require(observed, "night placement on an open column");
        h.tick();
        h.both({h.action()});
    }
}

CIRCUIT_TEST("trial spawners and hives announce their creatures without the smoke of a cage") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (auto kind : {EntityKind::zombie, EntityKind::cow, EntityKind::bee}) {
        Cages h(version, runtime::strict_engine_factory());
        const auto part = [&](std::string_view name) {
            const auto id = registry::find_block(h.bundle.schema.content_release, name).value();
            return BlockState::registered(registry::block(id).default_state);
        };
        std::vector<CommandBody> field{SetDifficulty{2}, SetGameRule{"doDaylightCycle", 0}, SetDayTime{6000},
                                       SetGameRule{"doMobSpawning", 1}, PlayerMode{player, 0}};
        for (int x = 2; x <= 10; ++x) for (int z = 2; z <= 10; ++z) field.push_back(place({x, -1, z}, part("grass_block")));
        h.tick(std::move(field));
        SetBlock write{cage, part(kind == EntityKind::bee ? "beehive" : "trial_spawner").raw(), {}, true};
        if (kind == EntityKind::bee) {
            contracts::apiary::Bee bee;
            bee.ticks = 700;
            write.hive = contracts::apiary::Record({{}, {bee}});
        } else {
            trial::Config config;
            trial::Spawn choice;
            choice.id = gameplay::entity_kind_name(kind);
            config.potentials.push_back({std::move(choice), 1});
            trial::Spawner device;
            device.normal = device.ominous = config;
            write.trial = trial::Record(std::move(device));
        }
        h.drain();
        h.tick({write});
        const auto born = [&] {
            const auto dump = h.engine->dump();
            const auto& all = dump.level(level).entities;
            return std::ranges::count(all, kind, &Entity::kind);
        };
        for (int i = 0; i < 160 && !born(); ++i) h.tick();
        require(born() != 0, std::string("a birth of ") + std::string(gameplay::entity_kind_name(kind)));
        const auto spawns = h.selected({h.packet("add_entity")});
        require(std::ssize(spawns) == born(), std::format("{} announcements for {} births of {} in {}", spawns.size(), born(),
                                                          gameplay::entity_kind_name(kind), version));
    }
}

CIRCUIT_TEST("first-generation cameras keep their existing block stream without cage notifications") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Cages h(version, runtime::strict_engine_factory(), view::ChunkProjection::first_generation);
        h.tick({profile(AnimalSpecies::pig, -1)});
        h.both({h.wire.block_update(at, h.modern ? 2919 : 2916)});
        h.tick();
        h.both({});
    }
}
} // namespace
} // namespace circuit::test::avatar
