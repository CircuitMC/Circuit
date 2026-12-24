// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include "../../src/view/zombie_summon.hpp"
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>

namespace circuit::test::avatar {
namespace {
using gameplay::EntityKind;
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};

Bytes gold(const Host& h, int number) {
    const int id = h.bundle.protocol == 769 ? 859 : 885;
    const std::array slots{std::pair<std::uint8_t, server::WireStack>{0, {id, 1, 0, {}}}};
    return h.wire.set_equipment(number, slots);
}

Bytes speed(const Host& h, int number, bool baby, bool angry) {
    protocol::Writer out;
    out.varint(h.packet("update_attributes")).varint(number).varint(1)
       .varint(h.bundle.protocol == 769 ? 21 : 22).f64(.23f).varint(baby + angry);
    if (baby) out.string("minecraft:baby").f64(.5).u8(1);
    if (angry) out.string("minecraft:attacking").f64(.05).u8(0);
    return out.take();
}

CIRCUIT_TEST("zombified piglin summons separate natural swords from explicit equipment across dimensions") {
    using view::ZombieType;
    for (const auto version : versions) {
        Host h(version, portal_rules, nullptr, 1, true, {}, false, 2, false, engine_under_test());
        h.join();
        h.queue.admit(ticket(903, {}, 0), DimensionId::the_nether).value();
        h.tick({SetDifficulty{2}, SetDayTime{18000}});
        h.tick();
        h.selected({});
        const bool early = h.bundle.protocol == 769;
        const std::array<std::string_view, 3> here{"1", "0", "4"};
        const auto parse = [&](std::string_view literal) {
            return view::zombie_summon(h.bundle, h.wire, ZombieType::zombified_piglin, level, spawn, here, literal);
        };
        const auto equipped = parse(early ? "{HandItems:[{id:golden_sword},{}],IsBaby:1b}" :
                                             "{equipment:{mainhand:{id:golden_sword}},IsBaby:1b}");
        require(equipped && equipped->zombified_piglin && !equipped->drowned && equipped->baby &&
                equipped->equipment == std::vector<ItemStack>{{items::golden_sword, 1}}, "explicit equipment");
        require(!parse(early ? "{equipment:{}}" : "{HandItems:[{},{}]}") &&
                !parse("{IsBaby:3b}") && !parse("{Health:21f}") && !parse("{Sheared:1b}") &&
                !view::zombie_type("other:zombified_piglin") && !view::zombie_type("piglin"),
                "one release and one species per request");
        h.command("summon zombified_piglin 1 0 4");
        h.command("summon minecraft:zombified_piglin 2 0 4 {}");
        h.command("execute in the_nether run summon zombified_piglin 3 40 4 {NoAI:1b,IsBaby:1b}");
        h.command("execute in the_nether run summon zombified_piglin 3 -140000 4 {NoAI:1b}");
        h.tick();
        const auto state = h.engine->dump();
        const auto& here_bodies = state.overworld().entities;
        const auto& remote = state.level(DimensionId::the_nether).entities;
        require(here_bodies.size() == 2 && remote.size() == 1 && remote.front().kind == EntityKind::zombified_piglin &&
                remote.front().zombie().baby && remote.front().zombie().no_ai, "dimension and height checks");
        require(here_bodies[0].zombie().loadout.get().equipment[0].item == items::golden_sword &&
                here_bodies[1].zombie().loadout.get().equipment[0].empty(), "normal and explicit defaults");
        const int add = h.packet("add_entity");
        const auto frames = h.selected({add, h.packet("set_equipment")});
        int count{};
        for (const auto& frame : frames) {
            auto in = protocol::open_packet(frame).value();
            if (in.id != add) continue;
            const int id = in.fields.varint().value();
            const auto uuid = in.fields.uuid().value();
            require(in.fields.varint() == (early ? 146 : 148), "release-specific piglin type");
            const auto& first = here_bodies.front().uuid;
            const bool natural = uuid == protocol::Uuid{first.high, first.low};
            require(bool(std::ranges::count(frames, gold(h, id))) == natural, "only the natural one carries a sword");
            ++count;
        }
        require(count == 2, "only local piglins appear");
    }
}

CIRCUIT_TEST("zombified piglin conversion replaces the pig before retirement and never repeats on restore") {
    for (const auto version : versions) for (bool baby : {false, true}) {
        Host h(version, portal_rules, nullptr, 1, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick({SetDifficulty{2}, SetDayTime{18000}, SetGameRule{"doFireTick", 0}});
        h.selected({});
        constexpr Vec3 feet{1.5, 0., 6.5};
        h.tick({SpawnAnimal{.species = AnimalSpecies::pig, .position = feet, .age = baby ? -300 : 0,
                            .controlled_livestock = !baby}});
        const int add = h.packet("add_entity"), data = h.packet("set_entity_data");
        const auto pig = h.selected({add});
        require(pig.size() == 1, "a visible pig");
        const auto original = protocol::open_packet(pig[0])->fields.varint().value();
        h.tick({SummonEntity{"minecraft:lightning_bolt", feet, {}}});
        const auto& log = h.engine->events();
        const auto conversion = std::ranges::find(log, TraceKind::piglin_conversion, &TraceRecord::kind);
        require(conversion != log.end() && conversion->key.root != conversion->a && conversion->c == 0,
                "the bolt owns the transition");
        const auto mob = h.engine->entity(level, {conversion->b});
        require(mob && mob->kind == EntityKind::zombified_piglin && mob->zombie().baby == baby &&
                mob->zombie().persistent && mob->zombie().health == 20.f, "one persistent piglin of the right age");
        const auto frames = h.selected({add, data, h.packet("set_equipment"), h.packet("remove_entities"),
                                        h.packet("update_attributes"), h.packet("level_event"), h.packet("move_entity_pos")});
        const auto start = std::ranges::find_if(frames, [&](const Bytes& packet) {
            auto frame = protocol::open_packet(packet).value();
            if (frame.id != add) return false;
            frame.fields.varint().value();
            return frame.fields.uuid() == protocol::Uuid{mob->uuid.high, mob->uuid.low};
        });
        require(start != frames.end(), "the converted entity receives a fresh UUID");
        const auto id = protocol::open_packet(*start)->fields.varint().value();
        const auto equipped = std::ranges::find(frames, gold(h, id));
        const auto removed = std::ranges::find(frames, h.wire.remove_entities({original}));
        const auto zero = protocol::Writer{}.varint(h.packet("move_entity_pos")).varint(id)
            .i16(0).i16(0).i16(0).boolean(mob->on_ground).take();
        const auto update = std::ranges::find(frames, zero);
        require(id != original && start < equipped && equipped < removed && removed < update && update != frames.end(),
                "sword before old pig retirement and initial movement afterwards");
        require(std::ranges::count(frames, speed(h, id, baby, false)) == (baby ? 2 : 0), "first baby speed update");
        require(std::ranges::none_of(frames, [&](const auto& f) {
            return protocol::open_packet(f)->id == h.packet("level_event");
        }), "no drowned or stray conversion cue");
        const auto uuid = mob->uuid;
        h.tick();
        const auto next = h.selected({data, h.packet("update_attributes")});
        require(std::ranges::count(next, speed(h, id, baby, false)) == (baby ? 0 : 1), "deferred adult speed");
        const auto flaming = std::ranges::any_of(next, [&](const auto& frame) {
            auto in = protocol::open_packet(frame).value();
            return in.id == data && in.fields.varint() == id && in.fields.u8() == 0 &&
                   in.fields.varint() == 0 && in.fields.u8() == 1;
        });
        require(flaming == (h.bundle.protocol == 769), "one transient legacy fire flag");
        h.tick();
        const auto clear = protocol::Writer{}.varint(data).varint(id).u8(0).varint(0).u8(0).u8(255).take();
        require(std::ranges::count(h.selected({data}), clear) == (flaming ? 1 : 0), "the flag clears");
        for (int turn = 0; turn < 40; ++turn) h.tick();
        storage::Checkpoint point{version, std::string(portal_rules), 7, h.engine->dump(), {}};
        const auto loaded = storage::decode_checkpoint(storage::encode_checkpoint(point)).value();
        Host reopened(version, portal_rules, &loaded.state, 1, false, {}, false, 2, false, engine_under_test());
        reopened.join();
        reopened.tick();
        const auto born = reopened.selected({add, h.packet("remove_entities")});
        require(born.size() == 1 && protocol::open_packet(born[0])->id == add, "no repeated conversion");
        auto identity = protocol::open_packet(born[0])->fields;
        identity.varint().value();
        require(identity.uuid() == protocol::Uuid{uuid.high, uuid.low}, "persistent replacement UUID");
    }
}

CIRCUIT_TEST("zombified piglin wounds keep the shooter and distinguish adult and baby death sounds") {
    for (auto version : versions) for (bool young : {false, true}) {
        Host h(version, portal_rules, nullptr, 0, true, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick({SetDifficulty{2}, SetGameRule{"doMobLoot", 0}, SetDayTime{18000},
                SetPlayerSlot{player, 36, {items::iron_sword, 1}}});
        h.selected({});
        h.tick({SpawnZombie{.position = {.5, 0., 2.1}, .health = 1.f, .baby = young,
                           .no_ai = true, .no_gravity = true, .zombified_piglin = true}});
        const int add = h.packet("add_entity"), sound = h.packet("sound"), damage = h.packet("damage_event");
        const auto born = h.selected({add});
        require(born.size() == 1, "one visible target");
        const int id = protocol::open_packet(born.front())->fields.varint().value();
        const int owner = h.sessions.find(h.id)->number;
        const auto pain = [&](const std::vector<Bytes>& frames, bool death) {
            const int holder = (h.bundle.protocol == 769 ? 1641 : 1717) - death;
            for (auto i = frames.begin(); i != frames.end(); ++i) {
                auto read = protocol::open_packet(*i).value();
                if (read.id != sound || read.fields.varint() != holder) continue;
                require(read.fields.varint() == 5 && read.fields.i32() == 4 && read.fields.i32() == 0 &&
                        read.fields.i32() == 16 && read.fields.f32() == 1.f, "hostile sound at its feet");
                const auto pitch = read.fields.f32().value();
                require(young ? pitch >= 1.3f && pitch <= 1.7f : pitch >= .8f && pitch <= 1.2f, "age pitch");
                return i;
            }
            throw std::logic_error("missing zombified piglin sound");
        };
        if (!young) {
            h.tick({SetPlayerSlot{player, offhand_slot, {items::snowball, 1}}, PlayerSnowball{player, offhand_slot, 0, 0, 32}});
            h.tick();
            const auto contact = h.selected({add, damage, sound});
            const auto ball = std::ranges::find_if(contact, [&](const auto& f) { return protocol::open_packet(f)->id == add; });
            require(ball != contact.end(), "one snowball");
            const auto thrown = protocol::open_packet(*ball)->fields.varint().value();
            require(std::ranges::find(contact, h.wire.damage_event(id, 43, owner, thrown)) < pain(contact, false),
                    "the projectile remains visible for its wound");
        }
        for (int step = 0; step < 20; ++step) h.tick();
        h.selected({});
        h.input(h.play("interact").varint(id).varint(1).boolean(false).take());
        h.tick();
        const auto& records = h.engine->events();
        const auto hit = std::ranges::find(records, TraceKind::hostile_hurt, &TraceRecord::kind);
        require(hit != records.end() && (hit->c & strike::zombified_piglin) && (hit->c & strike::killed),
                "melee keeps the original target species on death");
        const auto death = h.selected({damage, sound, h.packet("entity_event")});
        const auto killed = std::ranges::find(death, h.wire.entity_event(id, 3));
        const auto cue = pain(death, true);
        require(std::ranges::find(death, h.wire.damage_event(id, 34, owner, owner)) < cue &&
                cue < killed && killed != death.end(), "injury, death sound and death animation");
    }
}

CIRCUIT_TEST("zombified piglin anger keeps age modifiers, the delayed alarm and the fatal attack identity") {
    for (auto version : versions) for (bool baby : {false, true}) {
        Host seed(version, portal_rules);
        seed.tick({ticket(7, {}, 1), SetDifficulty{2}, SetDayTime{18000}, place({0, -1, 0}, blocks::stone()),
                   place({0, -1, 1}, blocks::stone())});
        auto scene = seed.engine->dump();
        auto& inventory = scene.players.emplace_back();
        inventory.player = player;
        auto& avatar = inventory.avatar.emplace();
        avatar.position = spawn;
        avatar.game_mode = 0;
        avatar.living.health = 1.f;
        auto& actor = scene.level(level).entities.emplace_back(EntityKind::zombified_piglin);
        actor.assign_spawn_id({scene.next_entity_id++});
        actor.uuid = {99, 1};
        actor.on_ground = actor.seeded = true;
        actor.tick_count = 7;
        actor.position = {.5, 0, 1.3};
        actor.zombie().persistent = true;
        actor.zombie().baby = baby;
        actor.zombie().activity.target = player;
        actor.zombie().activity.attack_delay = 5;
        actor.piglin() = {.angry_at = player, .anger_time = 610, .sound_delay = 3, .alert_delay = 100, .angry_speed = !baby};
        storage::Checkpoint point{version, std::string(portal_rules), 7, std::move(scene), {}};
        const auto loaded = storage::decode_checkpoint(storage::encode_checkpoint(point)).value();
        Host h(version, portal_rules, &loaded.state, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        const int add = h.packet("add_entity"), sound = h.packet("sound");
        const auto first = h.selected({add, h.packet("update_attributes")});
        const auto born = std::ranges::find_if(first, [&](const auto& frame) { return protocol::open_packet(frame)->id == add; });
        require(born != first.end(), "the saved attacker is visible");
        const auto id = protocol::open_packet(*born)->fields.varint().value();
        require(std::ranges::count(first, speed(h, id, baby, !baby)) == 1, "only adults get the attacking modifier");
        const int victim = h.sessions.find(h.id)->number;
        int calls{}, deaths{};
        for (int step = 2; step <= 9; ++step) {
            h.tick({PlayerMove{player, spawn, 0, 0, true}});
            const auto packets = h.selected({sound, h.packet("animate"), h.packet("damage_event"), h.packet("entity_event"),
                                             h.packet("system_chat"), h.packet("player_combat_kill")});
            for (const auto& frame : packets) {
                auto read = protocol::open_packet(frame).value();
                if (read.id != sound || read.fields.varint() != (h.bundle.protocol == 769 ? 1639 : 1715)) continue;
                ++calls;
                require(step == 3 && read.fields.varint() == 5, "alarm follows its own clock");
                read.fields.i32().value();
                read.fields.i32().value();
                read.fields.i32().value();
                const float volume = read.fields.f32().value();
                const float pitch = read.fields.f32().value();
                require(volume == 2.f && (baby ? pitch >= 2.33f && pitch <= 3.07f : pitch >= 1.43f && pitch <= 2.17f),
                        "age and volume of the hostile alarm");
            }
            const auto struck = std::ranges::find(packets, h.wire.damage_event(victim, 28, id, id));
            if (struck == packets.end()) continue;
            const auto death = std::ranges::find(packets, h.wire.entity_event(victim, 3));
            require(std::ranges::find(packets, h.wire.animate(id, 0)) < struck && struck < death && death != packets.end(),
                    "swing, wound and death of the target");
            require(std::ranges::count_if(packets, [](const auto& packet) {
                const auto has = [&](std::string_view key) {
                    return std::ranges::search(packet, std::as_bytes(std::span(key))).begin() != packet.end();
                };
                return has("death.attack.mob") && has("entity.minecraft.zombified_piglin") && has(protocol::Uuid{99, 1}.text());
            }) == 2, "chat and death screen name the original attacker");
            ++deaths;
            break;
        }
        require(calls == 1 && deaths == 1, "one alarm and one fatal hit after restore");
    }
}
} // namespace
} // namespace circuit::test::avatar
