// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <algorithm>
#include <array>
#include <span>

namespace circuit::test::avatar {
namespace {
enum class Contact { arrow, stronger, fatal, snow };

WorldDump range(const char* version, Contact contact) {
    Host seed(version, portal_rules);
    seed.tick({ticket(7, {}, 1), SetDifficulty{2}, SetGameRule{"doMobLoot", 1}});
    auto state = seed.engine->dump();
    const auto add = [&](EntityKind kind) -> Entity& {
        auto& e = state.level(level).entities.emplace_back(kind);
        e.assign_spawn_id({state.next_entity_id++});
        e.uuid = {99, e.id.value};
        return e;
    };
    auto& mob = add(EntityKind::endermite);
    mob.position = {4.5, 0, 7.5};
    mob.on_ground = true;
    mob.velocity.y = -.0784000015258789;
    mob.seeded = true;
    mob.own_random = 412;
    if (contact == Contact::fatal) mob.endermite().health = 1;
    const auto shot = [&](double speed) -> Entity& {
        auto& e = add(contact == Contact::snow ? EntityKind::snowball : EntityKind::arrow);
        // Both flights reach the leading edge on the second publication.
        e.position = {3.5 - speed, .2, 7.5};
        e.velocity = {speed, 0, 0};
        if (contact == Contact::snow) e.snowball().thrown = SnowballThrow{player};
        else e.arrow().shot.emplace().owner = player;
        return e;
    };
    auto& first = shot(1.5);
    if (contact == Contact::arrow) first.arrow().fire = 100;
    if (contact == Contact::stronger) shot(2.);
    return state;
}

CIRCUIT_TEST("endermite projectile feedback tracks source, guarded arrows, flame, reward and zero damage") {
    for (auto version : {"java-1.21.4", "java-1.21.8"})
        for (auto kind : {Contact::arrow, Contact::stronger, Contact::fatal, Contact::snow}) {
            const auto state = range(version, kind);
            Host h(version, portal_rules, &state, 1, false, {}, false, 2, false, engine_under_test());
            h.join();
            h.tick();
            const auto login = h.selected({h.packet("add_entity")});
            const bool pair = kind == Contact::stronger;
            require(login.size() == (pair ? 3U : 2U), "one endermite and visible flights");
            std::array<int, 4> ids{};
            for (const auto& frame : login) {
                auto fields = protocol::open_packet(frame)->fields;
                const auto id = fields.varint().value();
                const auto uuid = fields.uuid().value();
                require(uuid.high == 99 && uuid.low && uuid.low < ids.size() && !ids[uuid.low], "unambiguous birth");
                ids[uuid.low] = id;
            }
            const bool snow = kind == Contact::snow;
            const bool fatal = kind == Contact::fatal;
            const auto victim = ids[1];
            const auto owner = h.sessions.find(h.id)->number;
            const auto orb = h.packet(h.bundle.protocol == 772 ? "add_entity" : "add_experience_orb");
            const std::vector types{h.packet("damage_event"), h.packet("sound"), h.packet("entity_event"),
                                    h.packet("set_entity_data"), h.packet("set_entity_motion"),
                                    h.packet("remove_entities"), orb};
            h.tick();
            const auto frames = h.selected(types);
            const auto index = [&](const Bytes& bytes) {
                require(std::ranges::count(frames, bytes) == 1, "one projectile feedback packet");
                return static_cast<std::size_t>(std::ranges::find(frames, bytes) - frames.begin());
            };
            const auto at = index(h.wire.damage_event(victim, snow ? 43 : 0, owner, ids[2]));
            auto prefix = h.wire.endermite_hurt_sound(fatal, 36, 0, 60, 1, 0);
            prefix.resize(prefix.size() - 12);
            const auto& sound = frames.at(at + 1);
            require(sound.size() == prefix.size() + 12 && std::ranges::equal(prefix, std::span{sound}.first(prefix.size())),
                    "one hostile sound at the contact");
            const auto retired = index(h.wire.remove_entities({ids[2]}));
            const auto motion = h.wire.entity_motion(victim, {.4f, .36080000519752503, 0});
            require(at + 1 < retired && std::ranges::count(frames, motion) == 2 &&
                    std::ranges::count_if(frames, [&](const Bytes& packet) {
                        return protocol::open_packet(packet)->id == h.packet("damage_event");
                    }) == 1, "exactly one fresh hurt and its two velocity packets");
            const auto source = pair ? index(h.wire.remove_entities({ids[3]})) : retired;
            if (snow) {
                require(index(h.wire.entity_event(ids[2], 3)) < retired && frames.at(source + 1) == motion &&
                        frames.at(source + 2) == motion, "a snowball breaks without sending an arrow count or health");
            } else {
                server::Wire::PlayerData living{};
                living.health = fatal ? 0 : pair ? 4 : 5;
                living.arrows = pair ? 2 : 1;
                if (fatal) living.pose = 7;
                const auto meta = index(h.wire.player_data(victim, living));
                require(source < meta && frames.at(meta - 1) == motion && frames.at(meta + 1) == motion,
                        "the last projectile retires before the combined metadata and push");
                if (fatal) {
                    const auto death = index(h.wire.entity_event(victim, 3));
                    require(protocol::open_packet(frames.at(at + 2))->id == orb && at + 2 < death && death < retired,
                            "the orb appears before death status and arrow retirement");
                }
            }
            if (kind == Contact::arrow) {
                h.tick();
                server::Wire::PlayerData burning{};
                burning.flags = 1;
                require(std::ranges::count(h.selected(types), h.wire.player_data(victim, burning)) == 1,
                        "a flaming hit starts the fire flag on the following turn");
            }
        }
}
} // namespace
} // namespace circuit::test::avatar
