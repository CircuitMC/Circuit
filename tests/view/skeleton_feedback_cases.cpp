// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>

namespace circuit::test::avatar {
namespace {
using gameplay::EntityKind;

constexpr auto releases = {"java-1.21.4", "java-1.21.8"};

std::size_t unique_packet(const std::vector<Bytes>& frames, const Bytes& expected) {
    require(std::ranges::count(frames, expected) == 1, "one skeleton packet at this stage");
    return std::ranges::find(frames, expected) - frames.begin();
}

std::size_t first_packet(const std::vector<Bytes>& frames, int type) {
    for (std::size_t i = 0; i < frames.size(); ++i)
        if (protocol::open_packet(frames[i])->id == type) return i;
    throw std::logic_error("missing skeleton packet type " + std::to_string(type));
}

CIRCUIT_TEST("skeleton shearing reaches both witnesses before the drops and keeps the breaking hand") {
    for (auto version : releases) for (int mode : {0, 1, 2}) {
        Host h(version, portal_rules, nullptr, 0, true, {}, false, 2, false, engine_under_test());
        h.join();
        const auto connection = h.network.connect(h.bundle.protocol);
        const auto peer = connection->id();
        h.network.admit({connection, {protocol::Uuid{2, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(peer, h.play("accept_teleportation").varint(1).take());
        std::size_t cursor{};
        h.tick({SetDifficulty{2}, SetDayTime{18000}});
        h.selected({});
        const bool machine = mode == 2;
        constexpr BlockPos box{1, 0, 2};
        const ItemStack last{items::shears, 1, 237};
        std::vector<CommandBody> commands{SpawnSkeleton{.species = SkeletonSpecies::bogged,
            .position = {machine ? 2.5 : .5, 0., 2.5}, .health = 16.f, .no_ai = true, .no_gravity = true}};
        if (machine) {
            commands.emplace_back(place(box, blocks::dispenser(Direction::east)));
            commands.emplace_back(InsertItem{box, 0, last});
            commands.emplace_back(place({0, 0, 2}, blocks::redstone_block()));
        } else {
            commands.emplace_back(SetPlayerSlot{player, 36, last});
            commands.emplace_back(SetPlayerSlot{player, offhand_slot, last});
        }
        h.tick(std::move(commands));
        const int add = h.packet("add_entity");
        const auto born = h.selected({add});
        require(born.size() == 1, "one bogged");
        const int id = protocol::open_packet(born[0])->fields.varint().value();
        if (machine) {
            h.tick();
            h.tick();
        }
        const auto interact = [&](int hand) {
            h.input(h.play("interact").varint(id).varint(0).varint(hand).boolean(false).take());
        };
        h.selected({});
        h.selected(peer, cursor, {});
        if (!machine) interact(mode);
        h.tick();
        const int sound = h.packet("sound_entity"), meta = h.packet("set_entity_data");
        const auto types = std::vector{sound, add, meta, h.packet("entity_event")};
        const auto mark = protocol::Writer{}.varint(meta).varint(id).u8(16).varint(8).boolean(true).u8(255).take();
        for (bool self : {true, false}) {
            const auto frames = self ? h.selected(types) : h.selected(peer, cursor, types);
            const auto played = first_packet(frames, sound);
            auto cue = protocol::open_packet(frames[played]).value();
            require(cue.fields.varint() == 173 && cue.fields.varint() == (machine ? 4 : 7) &&
                    cue.fields.varint() == id && cue.fields.f32() == 1.f && cue.fields.f32() == 1.f,
                    "the same attached sound uses the right category");
            const auto state = unique_packet(frames, mark);
            std::size_t drops{};
            for (std::size_t i = 0; i < frames.size(); ++i) {
                auto frame = protocol::open_packet(frames[i]).value();
                if (frame.id == sound) require(i == played, "one cut sound per viewer");
                if (frame.id == add) {
                    require(played < i && i < state, "mushroom between sound and hair change");
                    ++drops;
                }
                if (frame.id == h.packet("entity_event")) require(!machine, "no player broke the machine tool");
            }
            require(drops == 2, "a separate entity for each roll");
            if (!machine) {
                const auto broken = unique_packet(frames, h.wire.entity_event(h.sessions.find(h.id)->number, 47 + mode));
                require(played < broken && broken < state, "the correct hand broke before the shorn update");
            }
        }
        if (!machine) {
            interact(1 - mode);
            h.tick();
            require(h.selected({add, sound}).empty() && h.selected(peer, cursor, {add, sound}).empty() &&
                    h.engine->player(player)->slots[mode ? 36 : offhand_slot] == last, "already shorn");
        }
    }
}

CIRCUIT_TEST("skeleton wounds and death use the target species for melee and projectile feedback") {
    for (auto version : releases) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        // Strays and bogged can drop a tipped arrow when a player deals the final blow.
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        for (auto type : {SkeletonSpecies::skeleton, SkeletonSpecies::stray, SkeletonSpecies::bogged}) {
            const bool bogged = type == SkeletonSpecies::bogged;
            const bool stray = type == SkeletonSpecies::stray;
            Host h(version, portal_rules, nullptr, 0, true, data, false, 2, false, engine_under_test());
            h.join();
            h.tick({SetDifficulty{2}, SetDayTime{18000}, SetPlayerSlot{player, 36, {items::iron_sword, 1}}});
            h.selected({});
            h.tick({SpawnSkeleton{.species = type, .position = {.5, 0., 2.1}, .health = 6.f,
                                  .no_ai = true, .no_gravity = true}});
            const auto born = h.selected({h.packet("add_entity")});
            require(born.size() == 1, "one target");
            const auto id = protocol::open_packet(born.front())->fields.varint().value();
            const int self = h.sessions.find(h.id)->number;
            const int sound = h.packet("sound"), damage = h.packet("damage_event"), status = h.packet("entity_event");
            const bool early = h.bundle.protocol == 769;
            const auto cue = [&](const std::vector<Bytes>& frames, bool fatal) {
                const int hurt = bogged ? 172 : stray ? (early ? 1413 : 1454) : (early ? 1293 : 1334);
                const int holder = hurt - (fatal ? (bogged || stray ? 1 : 9) : 0);
                for (std::size_t i = 0; i < frames.size(); ++i) {
                    auto frame = protocol::open_packet(frames[i]).value();
                    if (frame.id != sound || frame.fields.varint() != holder) continue;
                    require(frame.fields.varint() == 5, "hostile sound category");
                    return i;
                }
                throw std::logic_error("skeleton sound holder " + std::to_string(holder));
            };
            h.tick({SetPlayerSlot{player, offhand_slot, {items::snowball, 1}}, PlayerSnowball{player, offhand_slot, 0, 0, 32}});
            h.tick();
            const auto contact = h.selected({h.packet("add_entity"), sound, damage, status, h.packet("remove_entities")});
            const int thrown = protocol::open_packet(contact.at(first_packet(contact, h.packet("add_entity"))))->fields.varint().value();
            const auto impact = unique_packet(contact, h.wire.damage_event(id, 43, self, thrown));
            require(impact < cue(contact, false) && impact < unique_packet(contact, h.wire.remove_entities({thrown})),
                    "snowball hurt identifies shooter and projectile while both are present");
            for (int i = 0; i < 20; ++i) h.tick();
            h.selected({});
            h.input(h.play("interact").varint(id).varint(1).boolean(false).take());
            h.tick();
            const auto faced = h.selected({sound, damage, status});
            const auto injury = unique_packet(faced, h.wire.damage_event(id, 34, self, self));
            const auto pain = cue(faced, true);
            require(injury < pain && pain < unique_packet(faced, h.wire.entity_event(id, 3)), "fatal melee order");
            const auto& trace = h.engine->events();
            const auto found = std::ranges::find(trace, TraceKind::hostile_hurt, &TraceRecord::kind);
            require(found != trace.end() && strike::skeleton_species(found->c) == type && (found->c & strike::killed),
                    "the victim species survives a fatal blow");
        }
    }
}

CIRCUIT_TEST("skeleton conversion flashes before the stray appears and never repeats on cold restore") {
    for (auto version : releases) {
        Host seed(version, portal_rules);
        const auto block = registry::find_block(seed.bundle.schema.content_release, "powder_snow").value();
        seed.tick({ticket(7, {}, 1), SetDifficulty{2}, SetDayTime{18000}});
        seed.tick({place({2, -1, 2}, blocks::stone()), place({2, 0, 2}, BlockState::registered(registry::block(block).default_state))});
        auto state = seed.engine->dump();
        auto& body = state.level(level).entities.emplace_back(EntityKind::skeleton);
        body.assign_spawn_id({state.next_entity_id++});
        body.uuid = {99, 1};
        body.position = {2.5, 0, 2.5};
        body.seeded = body.on_ground = true;
        body.tick_count = 441;
        auto& actor = body.skeleton();
        actor.no_gravity = true;
        actor.persistent = actor.left_handed = true;
        actor.in_snow_time = 140;
        actor.conversion_time = 1;
        const auto saved = [&](WorldDump image) {
            storage::Checkpoint point{version, std::string(portal_rules), 7, std::move(image), {}};
            return storage::decode_checkpoint(storage::encode_checkpoint(point)).value();
        };
        const auto initial = saved(std::move(state));
        Host h(version, portal_rules, &initial.state, 1, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        const int add = h.packet("add_entity"), meta = h.packet("set_entity_data"), effect = h.packet("level_event");
        const auto types = std::vector{add, meta, effect, h.packet("remove_entities")};
        const auto first = h.selected(types);
        const int old = protocol::open_packet(first.at(first_packet(first, add)))->fields.varint().value();
        const auto frozen = protocol::Writer{}.varint(meta).varint(old).u8(5).varint(8).boolean(true)
            .u8(9).varint(3).f32(20.f).u8(15).varint(0).u8(2).u8(16).varint(8).boolean(true).u8(255).take();
        require(std::ranges::find(first, frozen) != first.end(), "the final turn still has the converting metadata");
        h.tick();
        const auto frames = h.selected(types);
        const auto event = unique_packet(frames, h.wire.level_event(1048, {2, 0, 2}, 0));
        const auto born = first_packet(frames, add);
        auto added = protocol::open_packet(frames[born]).value();
        const auto next = added.fields.varint().value();
        const auto uuid = added.fields.uuid().value();
        require(next != old && uuid != protocol::Uuid{99, 1} && added.fields.varint() == (h.bundle.protocol == 769 ? 121 : 123),
                "a new stray identity");
        require(event < born && born < unique_packet(frames, h.wire.remove_entities({old})),
                "the world event precedes both identity changes");
        const auto loaded = saved(h.engine->dump());
        Host fresh(version, portal_rules, &loaded.state, 1, false, {}, false, 2, false, engine_under_test());
        fresh.join();
        fresh.tick();
        fresh.tick();
        const auto restored = fresh.selected({add, effect, h.packet("remove_entities")});
        require(restored.size() == 1 && protocol::open_packet(restored.front())->id == add, "no stale effects or removal");
        auto persisted = protocol::open_packet(restored.front()).value();
        persisted.fields.varint().value();
        require(persisted.fields.uuid() == uuid, "the stray identity survives restart");
    }
}
} // namespace
} // namespace circuit::test::avatar
