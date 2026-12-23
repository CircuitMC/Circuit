// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <algorithm>
#include <span>

namespace circuit::test::avatar {
namespace {
struct FishScene : Host {
    net::ConnId witness;
    std::size_t cursor{};
    static constexpr Vec3 at{.5, 0., 2.5};
    int own{}, remote{};
    EntityId fish_id{};
    explicit FishScene(const char* version, FishSpecies species, bool silent, std::uint8_t puff = 0)
        : Host(version, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test()) {
        join();
        const auto peer = network.connect(bundle.protocol);
        witness = peer->id();
        network.admit({peer, {protocol::Uuid{4, 7}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(witness, play("accept_teleportation").varint(1).take());
        tick();
        selected({});
        selected(witness, cursor, {});
        SpawnFish fish{};
        fish.species = species;
        fish.position = at;
        fish.variant = species == FishSpecies::salmon ? 1 : 0;
        fish.puff = puff;
        fish.no_ai = fish.no_gravity = fish.persistent = true;
        fish.silent = silent;
        tick({SetDifficulty{2}, SetGameRule{"doMobLoot", 0}, SetPlayerSlot{player, hotbar_first, {items::diamond_sword, 1}}, fish});
        const auto adds = selected({packet("add_entity")});
        require(adds.size() == 1, "one visible fish");
        own = protocol::open_packet(adds.front())->fields.varint().value();
        const auto seen = selected(witness, cursor, {packet("add_entity")});
        require(seen.size() == 1, "observer tracks the same fish");
        remote = protocol::open_packet(seen.front())->fields.varint().value();
        const auto& events = engine->events();
        const auto born = std::ranges::find(events, TraceKind::entity_spawned, &TraceRecord::kind);
        require(born != events.end(), "fish spawn");
        fish_id = {born->a};
        selected(witness, cursor, {});
    }

    std::vector<Bytes> frames(bool self, std::vector<int> kinds) {
        return selected(self ? id : witness, self ? read : cursor, std::move(kinds));
    }
};

CIRCUIT_TEST("fish feedback pairs a lethal attack with a species voice and size-dependent particles") {
    using enum FishSpecies;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto species : {cod, salmon, tropical_fish, pufferfish}) for (bool silent : {false, true}) {
            FishScene h(version, species, silent);
            const auto attacker = h.sessions.find(h.id)->number;
            h.tick({PlayerAttackAnimal{player, h.fish_id, 30}});
            const auto& events = h.engine->events();
            const auto hit = std::ranges::find(events, TraceKind::fish_hurt, &TraceRecord::kind);
            require(hit != events.end() && events.end() - hit > 2 && hit[1].kind == TraceKind::animal_strike_sound &&
                    hit[2].kind == TraceKind::animal_strike_motion, "one accepted attack");
            auto prefix = h.wire.fish_sound(species, server::Wire::FishSound::death, 4, 0, 20, 1.f, 0);
            prefix.resize(prefix.size() - 12);
            const auto height = species == cod ? .3f : species == pufferfish ? .35f : .4f;
            const auto particles = h.wire.particles(server::Wire::Particle::damage_indicator,
                                                    {.5, height * .5, 2.5}, {.1, 0, .1}, .2F, 1);
            for (bool self : {false, true}) {
                const auto id = self ? h.own : h.remote;
                const auto frames = h.frames(self, {h.packet("damage_event"), h.packet("sound"),
                                                     h.packet("entity_event"), h.packet("level_particles")});
                const auto hurt = std::ranges::find(frames, h.wire.damage_event(id, 34, attacker, attacker));
                const auto death = std::ranges::find(frames, h.wire.entity_event(id, 3));
                require(hurt < death && death != frames.end(), "player damage precedes death");
                const auto voice = [&](const Bytes& frame) {
                    return frame.size() == prefix.size() + 12 && std::ranges::equal(prefix, std::span{frame}.first(prefix.size()));
                };
                require(std::ranges::count_if(frames, voice) == !silent && (silent || voice(hurt[1])),
                        "only audible fish play their own death sound");
                require(std::ranges::count(frames, particles) == 1, "even a silent fish shows a damage indicator");
            }
        }
    }
}

CIRCUIT_TEST("fish feedback keeps the pufferfish warning and poison local to the stung player") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (int puff : {0, 1, 2}) for (bool silent : {false, true}) {
            FishScene h(version, FishSpecies::pufferfish, silent, static_cast<std::uint8_t>(puff));
            const auto victim = h.sessions.find(h.id)->number;
            h.tick({PlayerMove{player, {.5, 0., 2.2}, 0, 0, true}});
            const auto warning = h.wire.game_event(9, 0);
            const auto poison = h.wire.update_mob_effect(victim, 18, 0, 60 * puff, 14);
            const auto types = std::vector{h.packet("damage_event"), protocol::open_packet(warning)->id,
                                            protocol::open_packet(poison)->id};
            for (bool self : {false, true}) {
                const auto id = self ? h.own : h.remote;
                const auto frames = h.frames(self, types);
                const auto hit = h.wire.damage_event(victim, 28, id, id);
                require(std::ranges::count(frames, hit) == (puff != 0), "only inflated fish inflict contact damage");
                require(std::ranges::count(frames, warning) == (puff && self && !silent), "personal warning");
                require(std::ranges::count(frames, poison) == (puff && self), "a silent sting can still poison");
                if (self && puff && !silent)
                    require(std::ranges::find(frames, hit) < std::ranges::find(frames, warning) &&
                            std::ranges::find(frames, warning) < std::ranges::find(frames, poison),
                            "the warning follows damage and precedes poison");
            }
            h.tick();
            require(h.frames(true, types).empty(), "the hurt cooldown prevents repeated feedback");
        }
    }
}

} // namespace
} // namespace circuit::test::avatar
